#pragma once
#include <winsock2.h>
#include <bcrypt.h>
#include "../Common/etc/CoreType.h"

class RUDPSession;

class ISessionReservationAccess
{
	friend class RUDPSessionBroker;

public:
	virtual ~ISessionReservationAccess() = default;

private:
	// The session owns its key buffers and handles.
	virtual void AbortReservedSession(RUDPSession& session) = 0;
	virtual void SetSessionReservedTime(RUDPSession& session, unsigned long long now) = 0;
	[[nodiscard]]
	virtual const unsigned char* GetSessionKey(const RUDPSession& session) = 0;
	virtual void SetSessionKey(RUDPSession& session, const unsigned char* inSessionKey) = 0;
	[[nodiscard]]
	virtual const unsigned char* GetSessionSalt(const RUDPSession& session) = 0;
	virtual void SetSessionSalt(RUDPSession& session, const unsigned char* inSessionSalt) = 0;
	[[nodiscard]]
	virtual const BCRYPT_KEY_HANDLE& GetSessionKeyHandle(const RUDPSession& session) = 0;
	virtual void SetSessionKeyHandle(RUDPSession& session, const BCRYPT_KEY_HANDLE& inKeyHandle) = 0;
	[[nodiscard]]
	virtual unsigned char* GetSessionKeyObjectBuffer(const RUDPSession& session) = 0;
	virtual void SetSessionKeyObjectBuffer(RUDPSession& session, unsigned char* inKeyObjectBuffer) = 0;
	virtual void GetServerPortAndSessionId(const RUDPSession& session, PortType& outServerPort, SessionIdType& outSessionId) = 0;
};
