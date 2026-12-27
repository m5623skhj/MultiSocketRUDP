#pragma once
#include "ISessionRIOInitAccess.h"
#include "ISessionLifecycleAccess.h"
#include "ISessionPacketProcessingAccess.h"
#include "ISessionSendRecvAccess.h"
#include "ISessionReservationAccess.h"

// One Core-owned implementation. Each consumer sees only its own interface.
class RUDPSessionAccess final
	: public ISessionRIOInitAccess
	, public ISessionLifecycleAccess
	, public ISessionPacketProcessingAccess
	, public ISessionSendRecvAccess
	, public ISessionReservationAccess
{
private:
	// ISessionRIOInitAccess
	bool InitializeSessionRIO(RUDPSession& session,
		const RIO_EXTENSION_FUNCTION_TABLE& rioFunctionTable,
		const RIO_CQ& recvCQ, const RIO_CQ& sendCQ) override;

	// ISessionLifecycleAccess
	void SetSessionId(RUDPSession& session, SessionIdType sessionId) override;
	void SetThreadId(RUDPSession& session, ThreadIdType threadId) override;
	void InitializeSession(RUDPSession& session) override;
	void RecvContextReset(RUDPSession& session) override;
	void SendHeartbeatPacket(RUDPSession& session, const unsigned long long now) override;
	bool CheckReservedSessionTimeout(const RUDPSession& session, unsigned long long now) override;
	void AbortReservedSession(RUDPSession& session) override;

	// ISessionPacketProcessingAccess
	bool TryConnect(RUDPSession& session, NetBuffer& recvPacket, const sockaddr_in& clientAddr) override;
	bool CanProcessPacket(const RUDPSession& session, const sockaddr_in& clientAddr) override;
	bool OnRecvPacket(RUDPSession& session, NetBuffer& recvPacket) override;
	bool OnUnreliablePacket(RUDPSession& session, NetBuffer& recvPacket) override;
	void RefreshLastRecvPacketTime(RUDPSession& session, unsigned long long now) override;
	void OnSendReply(RUDPSession& session, NetBuffer& recvPacket) override;
	void Disconnect(RUDPSession& session, NetBuffer& recvPacket) override;
	const unsigned char* GetSessionSalt(const RUDPSession& session) override;
	const BCRYPT_KEY_HANDLE& GetSessionKeyHandle(const RUDPSession& session) override;

	// ISessionSendRecvAccess
	SOCKET GetSocket(const RUDPSession& session) override;
	std::shared_mutex& GetSocketMutex(const RUDPSession& session) override;
	RecvBuffer& GetRecvBuffer(RUDPSession& session) override;
	RIO_RQ GetRecvRIORQ(const RUDPSession& session) override;
	std::atomic<IO_MODE>& GetSendIOMode(RUDPSession& session) override;
	bool IsNothingToSend(RUDPSession& session) override;
	SendPacketInfo* TryGetFrontAndPop(RUDPSession& session) override;
	SendPacketInfo* TakeReservedSendPacketInfo(RUDPSession& session) override;
	void SetReservedSendPacketInfo(RUDPSession& session, SendPacketInfo* info) override;
	size_t GetSendPacketInfoQueueSize(RUDPSession& session) override;
	char* GetRIOSendBuffer(RUDPSession& session) override;
	RIO_BUFFERID GetSendBufferId(const RUDPSession& session) override;
	RIO_RQ GetSendRIORQ(const RUDPSession& session) override;
	std::set<MultiSocketRUDP::PacketSequenceSetKey>& GetCachedSequenceSet(RUDPSession& session) override;

	// ISessionReservationAccess
	void SetSessionReservedTime(RUDPSession& session, unsigned long long now) override;
	const unsigned char* GetSessionKey(const RUDPSession& session) override;
	void SetSessionKey(RUDPSession& session, const unsigned char* inSessionKey) override;
	void SetSessionSalt(RUDPSession& session, const unsigned char* inSessionSalt) override;
	void SetSessionKeyHandle(RUDPSession& session, const BCRYPT_KEY_HANDLE& inKeyHandle) override;
	unsigned char* GetSessionKeyObjectBuffer(const RUDPSession& session) override;
	void SetSessionKeyObjectBuffer(RUDPSession& session, unsigned char* inKeyObjectBuffer) override;
	void GetServerPortAndSessionId(const RUDPSession& session, PortType& outServerPort, SessionIdType& outSessionId) override;
};
