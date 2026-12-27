#pragma once
#include "../Common/etc/CoreType.h"

class MultiSocketRUDPCore;

class RUDPSession;

class ISessionLifecycleAccess
{
	friend class RUDPSessionManager;

public:
	virtual ~ISessionLifecycleAccess() = default;

private:
	// Always check the real session owner, even when other operations are mocked.
	[[nodiscard]]
	static bool IsOwnedByCore(const RUDPSession& session, const MultiSocketRUDPCore& core);

	virtual void SetSessionId(RUDPSession& session, SessionIdType sessionId) = 0;
	virtual void SetThreadId(RUDPSession& session, ThreadIdType threadId) = 0;
	virtual void InitializeSession(RUDPSession& session) = 0;
	virtual void RecvContextReset(RUDPSession& session) = 0;
	virtual void SendHeartbeatPacket(RUDPSession& session, const unsigned long long now) = 0;
	[[nodiscard]]
	virtual bool CheckReservedSessionTimeout(const RUDPSession& session, unsigned long long now) = 0;
	virtual void AbortReservedSession(RUDPSession& session) = 0;
};
