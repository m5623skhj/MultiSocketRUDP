#pragma once
#include <winsock2.h>
#include <bcrypt.h>
#include "NetServerSerializeBuffer.h"

class RUDPSession;

class ISessionPacketProcessingAccess
{
	friend class RUDPPacketProcessor;

public:
	virtual ~ISessionPacketProcessingAccess() = default;

private:
	[[nodiscard]]
	virtual bool TryConnect(RUDPSession& session, NetBuffer& recvPacket, const sockaddr_in& clientAddr) = 0;
	[[nodiscard]]
	virtual bool CanProcessPacket(const RUDPSession& session, const sockaddr_in& clientAddr) = 0;
	[[nodiscard]]
	virtual bool OnRecvPacket(RUDPSession& session, NetBuffer& recvPacket) = 0;
	[[nodiscard]]
	virtual bool OnUnreliablePacket(RUDPSession& session, NetBuffer& recvPacket) = 0;
	virtual void RefreshLastRecvPacketTime(RUDPSession& session, unsigned long long now) = 0;
	virtual void OnSendReply(RUDPSession& session, NetBuffer& recvPacket) = 0;
	virtual void Disconnect(RUDPSession& session, NetBuffer& recvPacket) = 0;
	[[nodiscard]]
	virtual const unsigned char* GetSessionSalt(const RUDPSession& session) = 0;
	[[nodiscard]]
	virtual const BCRYPT_KEY_HANDLE& GetSessionKeyHandle(const RUDPSession& session) = 0;
};
