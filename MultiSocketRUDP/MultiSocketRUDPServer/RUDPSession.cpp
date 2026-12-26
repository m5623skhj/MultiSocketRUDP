#include "PreCompile.h"
#include "RUDPSession.h"
#include "NetServerSerializeBuffer.h"
#include "MultiSocketRUDPCore.h"
#include "LogExtension.h"
#include "Logger.h"
#include "MemoryTracer.h"
#include "IOContext.h"
#include "CoreAccess.h"
#include "SendPacketInfo.h"
#include "../Common/PacketCrypto/PacketCryptoHelper.h"
#include "../Common/etc/UtilFunc.h"
#include <cstring>
#include <iostream>
#include <syncstream>
#include <stdexcept>

BYTE RUDPSession::maximumHoldingPacketQueueSize = 0;
unsigned long long RUDPSession::reservedSessionTimeoutMs = 30000;

RUDPSession::RUDPSession(MultiSocketRUDPCore& inCore)
	: flowManager(maximumHoldingPacketQueueSize)
	, sessionPacketOrderer(maximumHoldingPacketQueueSize)
	, rioContext()
	, core(inCore)
{
}

bool RUDPSession::InitializeRIO(const RIO_EXTENSION_FUNCTION_TABLE& rioFunctionTable, const RIO_CQ& rioRecvCQ, const RIO_CQ& rioSendCQ)
{
	return rioContext.Initialize(
		rioFunctionTable, 
		rioRecvCQ, 
		rioSendCQ, 
		socketContext.GetSocket(), 
		sessionId, 
		this,
		maximumHoldingPacketQueueSize);
}

void RUDPSession::InitializeSession()
{
	std::scoped_lock lock(sendLifecycleMutex);
	assert(activeSendOperations == 0);
	sessionGeneration.fetch_add(1, std::memory_order_release);

	cryptoContext.Initialize();
	clientAddr = {};
	clientSockAddrInet = {};
	ioShutdownStarted = false;
	assert(activeIOCompletions.load(std::memory_order_acquire) == 0);
	activeIOCompletions.store(0, std::memory_order_release);
	sessionReservedTime = {};
	onSessionReleaseTime = {};
	lastReceivedPacketTime.store(0, std::memory_order_relaxed);
	receivedAckCount.store(0, std::memory_order_relaxed);
	lastReceivedAckSequence.store(0, std::memory_order_relaxed);
	acknowledgedPacketCount.store(0, std::memory_order_relaxed);
	lastAcknowledgedAtTick.store(0, std::memory_order_relaxed);
	lastAcknowledgedSequence.store(0, std::memory_order_relaxed);

	retransmissionTimeoutEstimator.Configure(
		core.GetInitialRetransmissionMs(),
		core.GetMinRetransmissionMs(),
		core.GetMaxRetransmissionMs());
	flowManager.Initialize(maximumHoldingPacketQueueSize);
	rioContext.GetSendContext().Reset();
	rioContext.GetSendContext().SetUnreliableQueueCapacity(core.GetUnreliableQueueCapacity());
	lastUnreliableSendSequence = 0;
	unreliableReceiveState.Reset();
	sessionPacketOrderer.Initialize(maximumHoldingPacketQueueSize);
	disconnectedReason = DISCONNECT_REASON::NOT_DISCONNECTED;

	stateMachine.SetDisconnected();
}

void RUDPSession::SetSessionId(const SessionIdType inSessionId)
{
	sessionId = inSessionId;
}

void RUDPSession::SetThreadId(const ThreadIdType inThreadId)
{
	threadId = inThreadId;
}

void RUDPSession::DoDisconnect(const DISCONNECT_REASON inDisconnectSession)
{
	{
		std::scoped_lock lock(sendLifecycleMutex);
		if (not stateMachine.TryTransitionToReleasing())
		{
			return;
		}

		disconnectedReason = inDisconnectSession;
	}

	SessionCoreAccess::PushToDisconnectTargetSession(core, *this);
}

bool RUDPSession::TryFinalizeDisconnect()
{
	if (not stateMachine.IsReleasing())
	{
		return false;
	}

	if (not BeginIOShutdown() || not CanFinalizeIO())
	{
		return false;
	}

	FinalizeRIOCleanup();
	rioContext.GetSendContext().ForEachAndClearSendPacketInfoMap([this](SendPacketInfo* info)
	{
		SessionCoreAccess::MarkSendPacketInfoErased(core, info, threadId);
		SendPacketInfo::Free(info);
	});

	if (stateMachine.GetSessionState() == SESSION_STATE::RELEASING)
	{
		OnReleased();
	}

	return true;
}

bool RUDPSession::SendPacket(IPacket& packet)
{
	if (not TryBeginSendOperation())
	{
		return false;
	}

	auto sendGuard = Util::MakeScopeExit([this]() { CompleteSendOperation(); });

	NetBuffer* buffer = NetBuffer::Alloc();
	if (buffer == nullptr)
	{
		LOG_ERROR("Buffer is nullptr in RUDPSession::SendPacket()");
		DoDisconnect(DISCONNECT_REASON::BY_ERROR);
		return false;
	}

	// Reserve the protocol fields without assigning a sequence before user serialization.
	std::unique_ptr<NetBuffer, decltype(&NetBuffer::Free)> bufferGuard(buffer, &NetBuffer::Free);
	constexpr int SEND_HEADER_SIZE = sizeof(PACKET_TYPE) + sizeof(PacketSequence) + sizeof(PacketId);
	buffer->MoveWritePos(SEND_HEADER_SIZE);
	const PacketId packetId = packet.GetPacketId();
	try
	{
		packet.PacketToBuffer(*buffer);
	}
	catch (const std::exception&)
	{
		// Container writers use runtime_error; only translate NetBuffer write errors.
		if (buffer->GetBufferError() != 2)
		{
			throw;
		}

		LOG_ERROR(std::format("RUDP serialization size rejected: packetId={}", packetId));
		return false;
	}

	if (not PacketCryptoHelper::FitsWireLimit(*buffer))
	{
		LOG_ERROR(std::format("RUDP send size rejected: packetId={} wireBytes={} limit={}", packetId,
			buffer->m_iWrite + AUTH_TAG_SIZE, MAX_WIRE_PACKET_SIZE));
		return false;
	}

	if (not SendPacket(*bufferGuard.release(), packetId))
	{
		DoDisconnect(DISCONNECT_REASON::BY_ERROR);
		return false;
	}

	return true;
}

bool RUDPSession::TryBeginSendOperation()
{
	std::scoped_lock lock(sendLifecycleMutex);
	if (not stateMachine.IsConnected())
	{
		return false;
	}

	++activeSendOperations;
	return true;
}

SessionSendContext::UnreliableQueueStats RUDPSession::GetUnreliableQueueStats()
{
	return rioContext.GetSendContext().GetUnreliableQueueStats();
}

bool RUDPSession::SendUnreliablePacket(IPacket& packet)
{
	if (not TryBeginSendOperation())
	{
		return false;
	}

	auto sendGuard = Util::MakeScopeExit([this]() { CompleteSendOperation(); });
	NetBuffer* buffer = NetBuffer::Alloc();
	if (buffer == nullptr)
	{
		return false;
	}

	std::unique_ptr<NetBuffer, decltype(&NetBuffer::Free)> bufferGuard(buffer, &NetBuffer::Free);
	buffer->MoveWritePos(sizeof(PACKET_TYPE) + sizeof(PacketSequence) + sizeof(PacketId));
	const PacketId packetId = packet.GetPacketId();
	try
	{
		packet.PacketToBuffer(*buffer);
	}
	catch (const std::exception&)
	{
		// Container writers use runtime_error; only translate NetBuffer write errors.
		if (buffer->GetBufferError() != 2)
		{
			throw;
		}

		LOG_ERROR(std::format("RUDP serialization size rejected: packetId={}", packetId));
		return false;
	}

	if (not PacketCryptoHelper::FitsWireLimit(*buffer))
	{
		LOG_ERROR(std::format("RUDP send size rejected: packetId={} wireBytes={} limit={}", packetId,
			buffer->m_iWrite + AUTH_TAG_SIZE, MAX_WIRE_PACKET_SIZE));
		return false;
	}

	// Keep numbering and queue admission ordered, but never lock around user code.
	std::scoped_lock lock(unreliableSendMutex);
	const auto sequence = ++lastUnreliableSendSequence;
	buffer->MoveWritePosThisPos(0);
	auto type = PACKET_TYPE::UNRELIABLE_SEND_TYPE;
	*buffer << type << sequence << packetId;
	buffer->MoveWritePosBeforeCallThisPos();
	return SendPacketImmediate(*bufferGuard.release(), sequence, false, false, true);
}

bool RUDPSession::TryBeginSendOperation(const uint32_t expectedGeneration)
{
	std::scoped_lock lock(sendLifecycleMutex);
	if (sessionGeneration.load(std::memory_order_acquire) != expectedGeneration ||
		not stateMachine.IsConnected())
	{
		return false;
	}

	++activeSendOperations;
	return true;
}

void RUDPSession::CompleteSendOperation()
{
	std::scoped_lock lock(sendLifecycleMutex);
	assert(activeSendOperations > 0);
	--activeSendOperations;
}

ThreadIdType RUDPSession::GetThreadId() const
{
	return threadId;
}

void RUDPSession::OnConnected(const SessionIdType inSessionId)
{
	UNREFERENCED_PARAMETER(inSessionId);

	OnConnected();
}

bool RUDPSession::SendPacket(NetBuffer& buffer, const PacketId packetId)
{
	PacketSequence packetSequence;
	{
		std::scoped_lock lock(rioContext.GetSendContext().GetPendingQueueLock());
		// Sequence allocation and FIFO admission must have the same order.
		packetSequence = rioContext.GetSendContext().IncrementLastSendPacketSequence();
		// Fill the reserved fields, then restore the end of the serialized body.
		buffer.MoveWritePosThisPos(0);
		auto packetType = PACKET_TYPE::SEND_TYPE;
		buffer << packetType << packetSequence << packetId;
		buffer.MoveWritePosBeforeCallThisPos();

		if (not rioContext.GetSendContext().IsPendingQueueEmpty() || not flowManager.CanSend(packetSequence))
		{
			if (not rioContext.GetSendContext().PushToPendingQueue(packetSequence, &buffer))
			{
				LOG_ERROR("Pending queue is full in RUDPSession::SendPacket()");
				NetBuffer::Free(&buffer);
				return false;
			}

			return true;
		}
	}

	return SendPacketImmediate(buffer, packetSequence, false, false);
}

bool RUDPSession::SendPacketImmediate(
	NetBuffer& buffer, 
	const PacketSequence inSendPacketSequence,
	const bool isReplyType, 
	const bool isCorePacket,
	const bool isUnreliable)
{
	if (not PacketCryptoHelper::FitsWireLimit(buffer))
	{
		LOG_ERROR(std::format("RUDP immediate size rejected: bytes={} limit={}", buffer.m_iWrite, MAX_WIRE_PACKET_SIZE));
		NetBuffer::Free(&buffer);
		return false;
	}

	const auto sendPacketInfo = sendPacketInfoPool->Alloc();
	if (sendPacketInfo == nullptr)
	{
		LOG_ERROR("SendPacketInfo is nullptr in RUDPSession::SendPacketImmediate()");
		NetBuffer::Free(&buffer);
		return false;
	}

	sendPacketInfo->Initialize(this, sessionGeneration.load(std::memory_order_acquire), &buffer, inSendPacketSequence, isReplyType);
	sendPacketInfo->isUnreliable = isUnreliable;
	// Preserve only protocol headers before encryption; do not move the buffer's read cursor.
	if (sendPacketInfo->RequiresRetransmission() && not buffer.m_bIsEncoded)
	{
		constexpr int TRANSPORT_HEADER_SIZE = sizeof(PACKET_TYPE) + sizeof(PacketSequence);
		if (buffer.GetUseSize() >= TRANSPORT_HEADER_SIZE)
		{
			const char* header = buffer.GetReadBufferPtr();
			std::memcpy(&sendPacketInfo->packetType, header, sizeof(PACKET_TYPE));
			if (not isCorePacket && buffer.GetUseSize() >= TRANSPORT_HEADER_SIZE + static_cast<int>(sizeof(PacketId)))
			{
				std::memcpy(&sendPacketInfo->packetId, header + TRANSPORT_HEADER_SIZE, sizeof(PacketId));
			}
		}
	}

	if (sendPacketInfo->RequiresRetransmission())
	{
		rioContext.GetSendContext().InsertSendPacketInfo(inSendPacketSequence, sendPacketInfo);
	}

	if (buffer.m_bIsEncoded == false)
	{
		const PACKET_DIRECTION direction = isUnreliable ? PACKET_DIRECTION::SERVER_TO_CLIENT_UNREL :
			(isReplyType ? PACKET_DIRECTION::SERVER_TO_CLIENT_REPLY : PACKET_DIRECTION::SERVER_TO_CLIENT);
		PacketCryptoHelper::EncodePacket(
			buffer,
			inSendPacketSequence,
			direction,
			cryptoContext.GetSessionSalt(),
			SESSION_SALT_SIZE,
			cryptoContext.GetSessionKeyHandle(),
			isCorePacket
		);
	}

	sendPacketInfo->wireBytes = static_cast<uint32_t>(buffer.m_iWrite);
	if (not buffer.m_bIsEncoded || not SessionCoreAccess::SendPacket(core, sendPacketInfo))
	{
		if (sendPacketInfo->RequiresRetransmission())
		{
			SessionCoreAccess::MarkSendPacketInfoErased(core, sendPacketInfo, threadId);
			rioContext.GetSendContext().EraseSendPacketInfo(inSendPacketSequence);
			SendPacketInfo::Free(sendPacketInfo);
		}
		else
		{
			sendPacketInfo->isErasedPacketInfo.store(true, std::memory_order_release);
			SendPacketInfo::Free(sendPacketInfo);
		}

		return false;
	}

	SendPacketInfo::Free(sendPacketInfo);
	return true;
}

void RUDPSession::TryFlushPendingQueue()
{
	if (not TryBeginSendOperation())
	{
		return;
	}

	auto sendGuard = Util::MakeScopeExit([this]() { CompleteSendOperation(); });

	std::vector<std::pair<PacketSequence, NetBuffer*>> sendBuffers;
	{
		std::scoped_lock lock(rioContext.GetSendContext().GetPendingQueueLock());
		while (not rioContext.GetSendContext().IsPendingQueueEmpty())
		{
			if (const auto& [sequence, _] = rioContext.GetSendContext().PendingQueueFront(); not flowManager.CanSend(sequence))
			{
				break;
			}

			std::pair<PacketSequence, NetBuffer*> item;
			rioContext.GetSendContext().PopFromPendingQueue(item);
			sendBuffers.push_back(item);
		}
	}

	size_t bufferIndex = 0;
	const size_t sendBuffersSize = sendBuffers.size();
	for (; bufferIndex < sendBuffersSize; ++bufferIndex)
	{
		auto& [packetSequence, buffer] = sendBuffers[bufferIndex];
		if (not SendPacketImmediate(*buffer, packetSequence, false, false))
		{
			DoDisconnect(DISCONNECT_REASON::BY_ERROR);
			++bufferIndex;
			break;
		}
	}

	for (; bufferIndex < sendBuffersSize; ++bufferIndex)
	{
		NetBuffer::Free(sendBuffers[bufferIndex].second);
	}
}

void RUDPSession::SendHeartbeatPacket(const unsigned long long now)
{
	if (not TryBeginSendOperation())
	{
		return;
	}

	auto sendGuard = Util::MakeScopeExit([this]() { CompleteSendOperation(); });

	if (not NeedToSendHeartbeat(now))
	{
		return;
	}

	NetBuffer* buffer = NetBuffer::Alloc();
	if (buffer == nullptr)
	{
		LOG_ERROR("Buffer is nullptr in RUDPSession::SendHeartbeatPacket()");
		DoDisconnect(DISCONNECT_REASON::BY_ERROR);
		return;
	}

	PacketSequence packetSequence;
	{
		std::scoped_lock lock(rioContext.GetSendContext().GetPendingQueueLock());
		const auto nextSequence = rioContext.GetSendContext().GetLastSendPacketSequence() + 1;
		if (not rioContext.GetSendContext().IsPendingQueueEmpty() || not flowManager.CanSend(nextSequence))
		{
			NetBuffer::Free(buffer);
			return;
		}

		packetSequence = rioContext.GetSendContext().IncrementLastSendPacketSequence();
		auto packetType = PACKET_TYPE::HEARTBEAT_TYPE;
		*buffer << packetType << packetSequence;
	}

	if (not SendPacketImmediate(*buffer, packetSequence, false, true))
	{
		DoDisconnect(DISCONNECT_REASON::BY_ERROR);
	}
}

void RUDPSession::RefreshLastReceivedPacketTime(unsigned long long now)
{
	lastReceivedPacketTime.store(now, std::memory_order_relaxed);
}

bool RUDPSession::NeedToSendHeartbeat(unsigned long long now) const
{
	if (not IsConnected())
	{
		return false;
	}

	return now - lastReceivedPacketTime.load(std::memory_order_relaxed) >= core.GetHeartbeatThreadSleepMs();
}

bool RUDPSession::CheckReservedSessionTimeout(const unsigned long long now) const
{
	return stateMachine.IsReserved() && (now - sessionReservedTime >= reservedSessionTimeoutMs);
}

void RUDPSession::AbortReservedSession()
{
	{
		std::scoped_lock lock(sendLifecycleMutex);
		if (not stateMachine.TryAbortReserved())
		{
			return;
		}

		disconnectedReason = DISCONNECT_REASON::BY_ABORT_RESERVED;
	}

	SessionCoreAccess::PushToDisconnectTargetSession(core, *this);
}

void RUDPSession::CloseSocket()
{
	std::unique_lock lock(socketContext.GetSocketMutex());
	socketContext.CloseSocket();
}

bool RUDPSession::BeginIOShutdown()
{
	{
		std::scoped_lock lock(sendLifecycleMutex);
		if (ioShutdownStarted)
		{
			return true;
		}

		if (activeSendOperations != 0)
		{
			return false;
		}

		const auto& recvBuffer = rioContext.GetRecvBuffer();
		if (recvBuffer.pendingRecvLogic.load(std::memory_order_acquire) != 0)
		{
			return false;
		}

		ioShutdownStarted = true;
	}

	if (stateMachine.GetSessionState() == SESSION_STATE::RELEASING)
	{
		OnDisconnected();
	}

	CloseSocket();
	return true;
}

void RUDPSession::BeginIOCompletion()
{
	activeIOCompletions.fetch_add(1, std::memory_order_acq_rel);
}

void RUDPSession::CompleteIOCompletion()
{
	const auto previous = activeIOCompletions.fetch_sub(1, std::memory_order_acq_rel);
	assert(previous > 0);
}

void RUDPSession::FinalizeRIOCleanup()
{
	assert(CanFinalizeIO());
	rioContext.Cleanup(SessionCoreAccess::GetRIOFunctionTable(core));
}

bool RUDPSession::CanFinalizeIO()
{
	std::scoped_lock lock(sendLifecycleMutex);
	return activeSendOperations == 0 && rioContext.IsDrained() &&
		activeIOCompletions.load(std::memory_order_acquire) == 0;
}

void RUDPSession::SetMaximumPacketHoldingQueueSize(const BYTE size)
{
	maximumHoldingPacketQueueSize = size;
}

RecvBuffer& RUDPSession::GetRecvBuffer()
{
	return rioContext.GetRecvBuffer();
}

std::shared_ptr<IOContext> RUDPSession::GetRecvBufferContext() const
{
	return rioContext.GetRecvBufferContext();
}

void RUDPSession::RecvContextReset()
{
	rioContext.RecvContextReset();
}

RIO_RQ RUDPSession::GetRecvRIORQ() const
{
	return rioContext.GetRIORQ();
}

RIO_RQ RUDPSession::GetSendRIORQ() const
{
	return rioContext.GetRIORQ();
}

bool RUDPSession::TryConnect(NetBuffer& recvPacket, const sockaddr_in& inClientAddr)
{
	PacketSequence packetSequence;
	SessionIdType recvSessionId;

	recvPacket >> packetSequence >> recvSessionId;
	if (packetSequence != LOGIN_PACKET_SEQUENCE || sessionId != recvSessionId)
	{
		return false;
	}

	if (not stateMachine.TryTransitionToConnected())
	{
		// A lost connection ACK must be recoverable without repeating connection setup.
		if (IsConnected() && CheckMyClient(inClientAddr))
		{
			SendReplyToClient(packetSequence);
		}

		// true is reserved for the first transition: the caller increments the user count.
		return false;
	}

	clientAddr = inClientAddr;
	memset(&clientSockAddrInet, 0, sizeof(clientSockAddrInet));
	clientSockAddrInet.Ipv4 = inClientAddr;

	constexpr PacketSequence startSequence = LOGIN_PACKET_SEQUENCE + 1;
	sessionPacketOrderer.Reset(startSequence);
	flowManager.Reset(startSequence);

	OnConnected(sessionId);
	SendReplyToClient(packetSequence);

	return true;
}

void RUDPSession::Disconnect(NetBuffer& recvPacket)
{
	UNREFERENCED_PARAMETER(recvPacket);
	DoDisconnect(DISCONNECT_REASON::NORMAL);
}

bool RUDPSession::OnRecvPacket(NetBuffer& recvPacket)
{
	PacketSequence packetSequence;
	recvPacket >> packetSequence;

	const PacketSequence nextExpectedSequence = sessionPacketOrderer.GetNextExpected();
	if (IsOlderRecvSequence(packetSequence, nextExpectedSequence))
	{
		SendReplyToClient(packetSequence);
		return true;
	}

	if (not flowManager.CanAccept(packetSequence))
	{
		return true;
	}

	const auto packetProcessResult = sessionPacketOrderer.OnReceive(
		packetSequence,
		recvPacket,
		[this](NetBuffer& buffer, const PacketSequence sequence) -> bool
		{
			return ProcessPacket(buffer, sequence);
		});

	switch (packetProcessResult)
	{
	case ON_RECV_RESULT::DUPLICATED_RECV:
	{
		SendReplyToClient(packetSequence);
		[[fallthrough]];
	}

	case ON_RECV_RESULT::PROCESSED:
	case ON_RECV_RESULT::PACKET_HELD:
	{
		return true;
	}

	case ON_RECV_RESULT::ERROR_OCCURED:
	{
		return false;
	}
	}

	return false;
}

bool RUDPSession::IsOlderRecvSequence(
	const PacketSequence sequence,
	const PacketSequence expectedSequence) noexcept
{
	return static_cast<int64_t>(sequence - expectedSequence) < 0;
}

bool RUDPSession::ProcessPacket(NetBuffer& recvPacket, const PacketSequence recvPacketSequence)
{
	if (not DispatchContentPacket(recvPacket))
	{
		return false;
	}

	flowManager.MarkReceived(recvPacketSequence);
	SendReplyToClient(recvPacketSequence);
	return true;
}

bool RUDPSession::OnUnreliablePacket(NetBuffer& packet)
{
	if (not IsConnected())
	{
		return false;
	}

	PacketSequence sequence;
	packet >> sequence;
	if (not unreliableReceiveState.Accept(sequence))
	{
		return true;
	}

	return DispatchContentPacket(packet);
}

bool RUDPSession::DispatchContentPacket(NetBuffer& recvPacket)
{
	if (not IsConnected())
	{
		return false;
	}

	PacketId packetId;
	recvPacket >> packetId;

	auto const handlerItor = packetFactoryMap.find(packetId);
	if (handlerItor == packetFactoryMap.end())
	{
		LOG_ERROR(std::format("Received unknown packet. packetId: {}", packetId));
		return false;
	}

	if (not handlerItor->second(this, &recvPacket)())
	{
		LOG_ERROR(std::format("Failed to process received packet. packetId: {}", packetId));
		return false;
	}

	return true;
}

void RUDPSession::SendReplyToClient(const PacketSequence recvPacketSequence)
{
	if (not TryBeginSendOperation())
	{
		return;
	}

	auto sendGuard = Util::MakeScopeExit([this]() { CompleteSendOperation(); });

	NetBuffer* buffer = NetBuffer::Alloc();
	if (buffer == nullptr)
	{
		LOG_ERROR("Buffer is nullptr in RUDPSession::SendReplyToClient()");
		DoDisconnect(DISCONNECT_REASON::BY_ERROR);
		return;
	}

	auto packetType = PACKET_TYPE::SEND_REPLY_TYPE;
	const BYTE advertiseWindow = flowManager.GetAdvertisableWindow();
	*buffer << packetType << recvPacketSequence << advertiseWindow;

	if (not SendPacketImmediate(*buffer, recvPacketSequence, true, true))
	{
		DoDisconnect(DISCONNECT_REASON::BY_ERROR);
	}
}

void RUDPSession::OnSendReply(NetBuffer& recvPacket)
{
	PacketSequence packetSequence;
	recvPacket >> packetSequence;
	// The processor has already authenticated this ACK; matching an outstanding send is separate.
	lastReceivedAckSequence.store(packetSequence, std::memory_order_relaxed);
	receivedAckCount.fetch_add(1, std::memory_order_relaxed);

	if (rioContext.GetSendContext().GetLastSendPacketSequence() < packetSequence)
	{
		return;
	}

	SendPacketInfo* sendPacketInfo = rioContext.GetSendContext().FindAndEraseSendPacketInfo(packetSequence);
	if (sendPacketInfo == nullptr)
	{
		return;
	}

	// ACK and retry exhaustion share one atomic completion point. A late ACK cannot undo failure.
	auto expected = SendPacketInfo::Completion::Pending;
	if (not sendPacketInfo->completion.compare_exchange_strong(expected, SendPacketInfo::Completion::Acknowledged,
		std::memory_order_acq_rel))
	{
		SessionCoreAccess::MarkSendPacketInfoErased(core, sendPacketInfo, threadId);
		SendPacketInfo::Free(sendPacketInfo);
		return;
	}

	flowManager.OnAckReceived(packetSequence);
	SessionCoreAccess::MarkSendPacketInfoErased(core, sendPacketInfo, threadId);
	lastAcknowledgedSequence.store(packetSequence, std::memory_order_relaxed);
	lastAcknowledgedAtTick.store(GetTickCount64(), std::memory_order_relaxed);
	acknowledgedPacketCount.fetch_add(1, std::memory_order_relaxed);
	std::chrono::steady_clock::duration rttSample{};
	if (sendPacketInfo->TryGetRttSample(std::chrono::steady_clock::now(), rttSample))
	{
		OnRttSample(rttSample);
	}

	SendPacketInfo::Free(sendPacketInfo);
	TryFlushPendingQueue();
}

void RUDPSession::TraceRetransmissionFailure(const SendPacketInfo& inPacketInfo, const PacketRetransmissionCount inRetryCount)
{
	std::chrono::steady_clock::time_point firstSent{}, lastSent{};
	{
		std::scoped_lock lock(inPacketInfo.rttSampleLock);
		firstSent = inPacketInfo.firstSendTime;
		lastSent = inPacketInfo.lastSendTime;
	}

	const auto now = std::chrono::steady_clock::now();
	const auto ageMs = [now](const auto inTime)
	{
		return inTime.time_since_epoch().count() == 0 ? -1LL
			: static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - inTime).count());
	};

	const auto lastAckTick = lastAcknowledgedAtTick.load(std::memory_order_relaxed);
	const auto nowTick = GetTickCount64();
	const auto lastAckAgeMs = lastAckTick == 0 ? -1LL : static_cast<long long>(nowTick - lastAckTick);
	std::osyncstream(std::cerr) << "[RudpRetransmission] timeMs="
		<< std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()
		<< " event=retry_limit session=" << GetSessionId() << " generation=" << inPacketInfo.ownerGeneration
		<< " transportType=" << static_cast<unsigned>(inPacketInfo.packetType) << " packetId=" << inPacketInfo.packetId
		<< " wireBytes=" << inPacketInfo.wireBytes << " completion=" << static_cast<unsigned>(inPacketInfo.completion.load(std::memory_order_acquire))
		<< " sequence=" << inPacketInfo.sendPacketSequence << " retryCount=" << inRetryCount
		<< " firstSentAgeMs=" << ageMs(firstSent) << " lastSentAgeMs=" << ageMs(lastSent)
		<< " rtoMs=" << GetRetransmissionTimeoutMs()
		<< " receivedAckCount=" << receivedAckCount.load(std::memory_order_relaxed)
		<< " lastReceivedAckSequence=" << lastReceivedAckSequence.load(std::memory_order_relaxed)
		<< " ackCount=" << acknowledgedPacketCount.load(std::memory_order_relaxed)
		<< " lastAckSequence=" << lastAcknowledgedSequence.load(std::memory_order_relaxed)
		<< " lastAckAgeMs=" << lastAckAgeMs
		<< " ackMarkedErased=" << inPacketInfo.isErasedPacketInfo.load(std::memory_order_acquire) << '\n';
}

void RUDPSession::OnRetransmissionTimeout() noexcept
{
	if (retransmissionTimeoutEstimator.OnTimeout(std::chrono::steady_clock::now()))
	{
		flowManager.OnTimeout();
	}
}

void RUDPSession::OnRttSample(const std::chrono::steady_clock::duration sample)
{
	retransmissionTimeoutEstimator.OnRttSample(sample);
}

std::shared_mutex& RUDPSession::GetSocketMutex() const
{
	return socketContext.GetSocketMutex();
}

SessionIdType RUDPSession::GetSessionId() const
{
	return sessionId;
}

SOCKET RUDPSession::GetSocket() const
{
	return socketContext.GetSocket();
}

sockaddr_in RUDPSession::GetSocketAddress() const
{
	return clientAddr;
}

SOCKADDR_INET RUDPSession::GetSocketAddressInet() const
{
	return clientSockAddrInet;
}

SOCKADDR_INET& RUDPSession::GetSocketAddressInetRef()
{
	return clientSockAddrInet;
}

bool RUDPSession::IsConnected() const
{
	return stateMachine.IsConnected();
}

bool RUDPSession::IsReserved() const
{
	return stateMachine.IsReserved();
}

bool RUDPSession::IsUsingSession() const
{
	return stateMachine.IsUsingSession();
}

unsigned int RUDPSession::GetRetransmissionTimeoutMs() const noexcept
{
	return retransmissionTimeoutEstimator.GetRtoMs();
}

SESSION_STATE RUDPSession::GetSessionState() const
{
	return stateMachine.GetSessionState();
}

bool RUDPSession::IsReleasing() const
{
	return stateMachine.IsReleasing();
}

uint32_t RUDPSession::GetSessionGeneration() const
{
	return sessionGeneration.load(std::memory_order_acquire);
}

bool RUDPSession::CanProcessPacket(const sockaddr_in& targetClientAddr) const
{
	return CheckMyClient(targetClientAddr) && not IsReleasing();
}

bool RUDPSession::CheckMyClient(const sockaddr_in& targetClientAddr) const
{
	if (clientAddr.sin_addr.S_un.S_addr != targetClientAddr.sin_addr.S_un.S_addr ||
		clientAddr.sin_port != targetClientAddr.sin_port)
	{
		return false;
	}

	return true;
}

void RUDPSession::SetStateMachineToDisconnect()
{
	stateMachine.SetDisconnected();
}

DISCONNECT_REASON RUDPSession::GetDisconnectedReason() const
{
	return disconnectedReason;
}

#if _DEBUG
void RUDPSession::SetReservedSessionTimeoutMsForTest(const unsigned long long inTimeoutMs)
{
	reservedSessionTimeoutMs = inTimeoutMs;
}

unsigned long long RUDPSession::GetReservedSessionTimeoutMsForTest()
{
	return reservedSessionTimeoutMs;
}
#endif

SessionCryptoContext& RUDPSession::GetCryptoContext()
{
	return cryptoContext;
}

const SessionCryptoContext& RUDPSession::GetCryptoContext() const
{
	return cryptoContext;
}

SessionSendContext& RUDPSession::GetSendContext()
{
	return rioContext.GetSendContext();
}

const SessionSendContext& RUDPSession::GetSendContext() const
{
	return rioContext.GetSendContext();
}
