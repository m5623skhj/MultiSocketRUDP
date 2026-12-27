#include "PreCompile.h"
#include "RUDPSessionAccess.h"
#include "RUDPSession.h"

bool RUDPSessionAccess::InitializeSessionRIO(RUDPSession& session, const RIO_EXTENSION_FUNCTION_TABLE& rioFunctionTable, const RIO_CQ& recvCQ, const RIO_CQ& sendCQ)
{
	return session.InitializeRIO(rioFunctionTable, recvCQ, sendCQ);
}

bool ISessionLifecycleAccess::IsOwnedByCore(const RUDPSession& session, const MultiSocketRUDPCore& core)
{
	return &session.core == &core;
}

void ISessionSendRecvAccess::BeginIOCompletion(RUDPSession& session)
{
	session.BeginIOCompletion();
}

void ISessionSendRecvAccess::CompleteIOCompletion(RUDPSession& session)
{
	session.CompleteIOCompletion();
}

void RUDPSessionAccess::SetSessionId(RUDPSession& session, const SessionIdType sessionId)
{
	session.SetSessionId(sessionId);
}

void RUDPSessionAccess::SetThreadId(RUDPSession& session, const ThreadIdType threadId)
{
	session.SetThreadId(threadId);
}

void RUDPSessionAccess::RecvContextReset(RUDPSession& session)
{
	session.RecvContextReset();
}

void RUDPSessionAccess::SendHeartbeatPacket(RUDPSession& session, const unsigned long long now)
{
	session.SendHeartbeatPacket(now);
}

bool RUDPSessionAccess::CheckReservedSessionTimeout(const RUDPSession& session, const unsigned long long now)
{
	return session.CheckReservedSessionTimeout(now);
}

void RUDPSessionAccess::AbortReservedSession(RUDPSession& session)
{
	session.AbortReservedSession();
}

void RUDPSessionAccess::InitializeSession(RUDPSession& session)
{
	session.InitializeSession();
}

bool RUDPSessionAccess::TryConnect(RUDPSession& session, NetBuffer& recvPacket, const sockaddr_in& clientAddr)
{
	return session.TryConnect(recvPacket, clientAddr);
}

bool RUDPSessionAccess::CanProcessPacket(const RUDPSession& session, const sockaddr_in& clientAddr)
{
	return session.CanProcessPacket(clientAddr);
}

void RUDPSessionAccess::OnSendReply(RUDPSession& session, NetBuffer& recvPacket)
{
	session.OnSendReply(recvPacket);
}

bool RUDPSessionAccess::OnRecvPacket(RUDPSession& session, NetBuffer& recvPacket)
{
	return session.OnRecvPacket(recvPacket);
}

bool RUDPSessionAccess::OnUnreliablePacket(RUDPSession& session, NetBuffer& recvPacket)
{
	return session.OnUnreliablePacket(recvPacket);
}

void RUDPSessionAccess::RefreshLastRecvPacketTime(RUDPSession& session, unsigned long long now)
{
	session.RefreshLastReceivedPacketTime(now);
}

RIO_BUFFERID RUDPSessionAccess::GetSendBufferId(const RUDPSession& session)
{
	return session.GetSendContext().GetSendBufferId();
}

std::atomic<IO_MODE>& RUDPSessionAccess::GetSendIOMode(RUDPSession& session)
{
	return session.GetSendContext().GetIOMode();
}

SendPacketInfo* RUDPSessionAccess::TryGetFrontAndPop(RUDPSession& session)
{
	return session.GetSendContext().TryGetFrontAndPop();
}

SendPacketInfo* RUDPSessionAccess::TakeReservedSendPacketInfo(RUDPSession& session)
{
	return session.GetSendContext().TakeReservedSendPacketInfo();
}

bool RUDPSessionAccess::IsNothingToSend(RUDPSession& session)
{
	return session.GetSendContext().IsNothingToSend();
}

std::set<MultiSocketRUDP::PacketSequenceSetKey>& RUDPSessionAccess::GetCachedSequenceSet(RUDPSession& session)
{
	return session.GetSendContext().GetCachedSequenceSet();
}

size_t RUDPSessionAccess::GetSendPacketInfoQueueSize(RUDPSession& session)
{
	return session.GetSendContext().GetSendPacketInfoQueueSize();
}

char* RUDPSessionAccess::GetRIOSendBuffer(RUDPSession& session)
{
	return session.GetSendContext().GetRIOSendBuffer();
}

void RUDPSessionAccess::SetReservedSendPacketInfo(RUDPSession& session, SendPacketInfo* reserveSendPacketInfo)
{
	return session.GetSendContext().SetReservedSendPacketInfo(reserveSendPacketInfo);
}

RecvBuffer& RUDPSessionAccess::GetRecvBuffer(RUDPSession& session)
{
	return session.GetRecvBuffer();
}

void RUDPSessionAccess::SetSessionReservedTime(RUDPSession& session, const unsigned long long now)
{
	session.sessionReservedTime = now;
}

unsigned char* RUDPSessionAccess::GetSessionKeyObjectBuffer(const RUDPSession& session)
{
	return session.GetCryptoContext().GetKeyObjectBuffer();
}

void RUDPSessionAccess::SetSessionKeyObjectBuffer(RUDPSession& session, unsigned char* inKeyObjectBuffer)
{
	session.GetCryptoContext().SetKeyObjectBuffer(inKeyObjectBuffer);
}

void RUDPSessionAccess::Disconnect(RUDPSession& session, NetBuffer& recvPacket)
{
	session.Disconnect(recvPacket);
}

std::shared_mutex& RUDPSessionAccess::GetSocketMutex(const RUDPSession& session)
{
	return session.GetSocketMutex();
}

SOCKET RUDPSessionAccess::GetSocket(const RUDPSession& session)
{
	return session.GetSocket();
}

RIO_RQ RUDPSessionAccess::GetRecvRIORQ(const RUDPSession& session)
{
	return session.GetRecvRIORQ();
}

RIO_RQ RUDPSessionAccess::GetSendRIORQ(const RUDPSession& session)
{
	return session.GetSendRIORQ();
}

const unsigned char* RUDPSessionAccess::GetSessionKey(const RUDPSession& session)
{
	return session.GetCryptoContext().GetSessionKey();
}

void RUDPSessionAccess::SetSessionKey(RUDPSession& session, const unsigned char* inSessionKey)
{
	session.GetCryptoContext().SetSessionKey(inSessionKey);
}

const unsigned char* RUDPSessionAccess::GetSessionSalt(const RUDPSession& session)
{
	return session.GetCryptoContext().GetSessionSalt();
}

void RUDPSessionAccess::SetSessionSalt(RUDPSession& session, const unsigned char* inSessionSalt)
{
	session.GetCryptoContext().SetSessionSalt(inSessionSalt);
}

const BCRYPT_KEY_HANDLE& RUDPSessionAccess::GetSessionKeyHandle(const RUDPSession& session)
{
	return session.GetCryptoContext().GetSessionKeyHandle();
}

void RUDPSessionAccess::SetSessionKeyHandle(RUDPSession& session, const BCRYPT_KEY_HANDLE& inKeyHandle)
{
	session.GetCryptoContext().SetSessionKeyHandle(inKeyHandle);
}

void RUDPSessionAccess::GetServerPortAndSessionId(const RUDPSession& session, PortType& outServerPort, SessionIdType& outSessionId)
{
	outServerPort = session.socketContext.GetServerPort();
	outSessionId = session.sessionId;
}
