#pragma once
#include <winsock2.h>
#include <MSWSock.h>

class RUDPSession;

class ISessionRIOInitAccess
{
	friend class RIOManager;

public:
	virtual ~ISessionRIOInitAccess() = default;

private:
	[[nodiscard]]
	virtual bool InitializeSessionRIO(RUDPSession& session,
		const RIO_EXTENSION_FUNCTION_TABLE& rioFunctionTable,
		const RIO_CQ& recvCQ, const RIO_CQ& sendCQ) = 0;
};
