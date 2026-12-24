#pragma once

#include "MultiSocketRUDPCore.h"
#include "MultiSocketRUDPCoreFunctionDelegate.h"
#include "RUDPPacketProcessor.h"
#include "RUDPSessionManager.h"
#include "RUDPThreadManager.h"
#include "../Common/etc/EnumTypes.h"
#include "RIOManager.h"

class MultiSocketRUDPCoreTestAccess
{
public:
	static bool InitializeSessionRelease(MultiSocketRUDPCore& core)
	{
		core.sessionReleaseEventHandle = CreateEvent(nullptr, FALSE, FALSE, nullptr);
		if (core.sessionReleaseEventHandle == nullptr)
		{
			return false;
		}
		MultiSocketRUDPCoreFunctionDelegate::Instance().Init(core);
		return true;
	}

	static void CleanupSessionRelease(MultiSocketRUDPCore& core)
	{
		core.SignalWorkerStopEvents();
		core.StopAllThreads();
		core.CloseWorkerEventHandles();
		MultiSocketRUDPCoreFunctionDelegate::Instance().Clear(core);
	}

	static bool StartReleaseWorker(MultiSocketRUDPCore& core)
	{
		core.sessionReleaseStopEventHandle = CreateEvent(nullptr, TRUE, FALSE, nullptr);
		if (core.sessionReleaseStopEventHandle == nullptr)
		{
			return false;
		}
		core.threadManager = std::make_unique<RUDPThreadManager>();
		core.threadManager->StartThreads(THREAD_GROUP::SESSION_RELEASE_THREAD,
			[&core](const std::stop_token& token, BYTE) { core.RunSessionReleaseThread(token); }, 1);
		return true;
	}

	// Use the real release pipeline with unregistered RIO buffers and no network threads.
	static bool InitializeReleasePool(MultiSocketRUDPCore& core, SessionFactoryFunc factory)
	{
		core.rioManager = std::make_unique<RIOManager>(core.sessionDelegate);
		core.sessionManager = std::make_unique<RUDPSessionManager>(2, core, core.sessionDelegate);
		return core.sessionManager->Initialize(1, std::move(factory));
	}

	static RUDPSessionManager& GetSessionManager(MultiSocketRUDPCore& core)
	{
		return *core.sessionManager;
	}

	static RUDPSession* AcquireSession(MultiSocketRUDPCore& core)
	{
		return core.AcquireSession();
	}

	static RUDPSession* ReserveSession(MultiSocketRUDPCore& core)
	{
		auto* session = core.AcquireSession();
		if (session == nullptr || core.InitReserveSession(*session) != CONNECT_RESULT_CODE::SUCCESS)
		{
			return nullptr;
		}
		return session;
	}

	static SESSION_RELEASE_RESULT ResolveReleaseRequest(RUDPSessionManager& manager,
		const SessionReleaseRequest request, RUDPSession*& target)
	{
		return manager.ResolveReleaseRequest(request, target);
	}

	static SESSION_RELEASE_RESULT FinalizeRelease(RUDPSessionManager& manager, const SessionReleaseRequest request)
	{
		return manager.FinalizeRelease(request);
	}

	using FinalizeResult = MultiSocketRUDPCore::SESSION_FINALIZE_RESULT;

	static FinalizeResult FinalizeSessionRelease(MultiSocketRUDPCore& core, const SessionReleaseRequest request)
	{
		return core.TryFinalizeSessionRelease(request, GetTickCount64());
	}

	static std::vector<SessionReleaseRequest> TakeReleaseRequests(MultiSocketRUDPCore& core)
	{
		return core.TakeReleaseRequests();
	}

	static void RequeueReleaseRequests(MultiSocketRUDPCore& core, const std::vector<SessionReleaseRequest>& requests)
	{
		core.RequeueReleaseRequests(requests);
	}

	static bool InitializeRecvLogic(MultiSocketRUDPCore& core)
	{
		const HANDLE eventHandle = CreateEvent(nullptr, FALSE, FALSE, nullptr);
		if (eventHandle == nullptr)
		{
			return false;
		}
		core.recvLogicThreadEventHandles.push_back(eventHandle);
		core.recvIOCompletedContexts.push_back(std::make_unique<MultiSocketRUDPCore::RecvIOCompletedQueue>());
		core.sessionManager = std::make_unique<RUDPSessionManager>(1, core, core.sessionDelegate);
		core.packetProcessor = std::make_unique<RUDPPacketProcessor>(*core.sessionManager, core.sessionDelegate);
		return true;
	}

	static bool EnqueueRecv(MultiSocketRUDPCore& core, const IOContext& context, NetBuffer* buffer)
	{
		return core.EnqueueContextResult(&context, buffer, 0);
	}

	static void ProcessRecvQueue(MultiSocketRUDPCore& core)
	{
		core.OnRecvPacket(0);
	}

	static std::vector<SessionIdType> WaitAndTakeReleaseSessionIds(MultiSocketRUDPCore& core)
	{
		if (WaitForSingleObject(core.sessionReleaseEventHandle, 5000) != WAIT_OBJECT_0)
		{
			return {};
		}
		return TakeReleaseSessionIds(core);
	}

	static std::vector<SessionIdType> TakeReleaseSessionIds(MultiSocketRUDPCore& core)
	{
		std::vector<SessionIdType> ids;
		for (const auto request : core.TakeReleaseRequests())
		{
			ids.push_back(request.sessionId);
		}
		return ids;
	}

	static void InitializeRetransmission(MultiSocketRUDPCore& core, const PacketRetransmissionCount limit)
	{
		core.retransmissionSchedulers.push_back(std::make_unique<RetransmissionScheduler>());
		core.maxPacketRetransmissionCount = limit;
	}

	static void SetRetransmissionLimit(MultiSocketRUDPCore& core, const PacketRetransmissionCount limit)
	{
		core.maxPacketRetransmissionCount = limit;
	}

	static void ProcessRetransmission(MultiSocketRUDPCore& core, SendPacketInfo* info)
	{
		core.ProcessRetransmission(info, 0);
	}

	static bool ReadOptionFile(
		MultiSocketRUDPCore& core,
		const std::wstring& coreOptionFilePath,
		const std::wstring& sessionBrokerOptionFilePath)
	{
		return core.ReadOptionFile(coreOptionFilePath, sessionBrokerOptionFilePath);
	}

	static void SetTimingOptions(
		MultiSocketRUDPCore& core,
		const unsigned int heartbeatMs,
		const unsigned int initialRtoMs,
		const unsigned int minRtoMs,
		const unsigned int maxRtoMs)
	{
		core.heartbeatThreadSleepMs = heartbeatMs;
		core.retransmissionMs = initialRtoMs;
		core.minRetransmissionMs = minRtoMs;
		core.maxRetransmissionMs = maxRtoMs;
	}

	static BYTE GetPacketHeaderCode() { return MultiSocketRUDPCore::GetPacketHeaderCodeForTest(); }
	static BYTE GetPacketXorCode() { return MultiSocketRUDPCore::GetPacketXorCodeForTest(); }
	static void SetPacketCodes(const BYTE headerCode, const BYTE xorCode)
	{
		MultiSocketRUDPCore::SetPacketCodesForTest(headerCode, xorCode);
	}

	static BYTE GetWorkerThreadCount(const MultiSocketRUDPCore& core) { return core.numOfWorkerThread; }
	static unsigned short GetSocketCount(const MultiSocketRUDPCore& core) { return core.numOfSockets; }
	static unsigned short GetUdpPortStart(const MultiSocketRUDPCore& core) { return core.udpPortStart; }
	static unsigned short GetUdpPortEnd(const MultiSocketRUDPCore& core) { return core.udpPortEnd; }
	static PacketRetransmissionCount GetMaxRetransmissionCount(const MultiSocketRUDPCore& core)
	{
		return core.maxPacketRetransmissionCount;
	}
	static unsigned int GetWorkerFrameMs(const MultiSocketRUDPCore& core) { return core.workerThreadOneFrameMs; }
	static unsigned int GetTimerTickMs(const MultiSocketRUDPCore& core) { return core.timerTickMs; }
	static BYTE GetMaximumHoldingQueueSize(const MultiSocketRUDPCore& core) { return core.maxHoldingPacketQueueSize; }
	static unsigned int GetSimulatedPacketLossPercent(const MultiSocketRUDPCore& core)
	{
		return core.simulatedPacketLossPercent;
	}
	static int GetSimulatedPacketLossSeed(const MultiSocketRUDPCore& core) { return core.simulatedPacketLossSeed; }
	static const std::string& GetCoreServerIp(const MultiSocketRUDPCore& core) { return core.coreServerIp; }
	static PortType GetSessionBrokerPort(const MultiSocketRUDPCore& core) { return core.sessionBrokerPort; }
	static void ReportFatalError(MultiSocketRUDPCore& core, const ServerFatalError& error)
	{
		core.ReportFatalError(error);
	}
};
