// Syntax-only test (/Zs). These member bodies exercise the actual caller's
// friend privileges and must never be linked into the test executable.
// One private operation per class detects class-wide friend grants, including
// grants on the Core itself that would bypass the role-specific classes.
#include "PreCompile.h"
#include "CoreAccess.h"
#include "RUDPIOHandler.h"
#include "RUDPSessionBroker.h"

void RUDPSession::DoDisconnect(DISCONNECT_REASON)
{
	[]<typename S, typename I, typename B, typename Core = MultiSocketRUDPCore>()
	{
		static_assert(!requires(Core& c) { c.AcquireSession(); });
		static_assert(requires(Core& c) { S::SendPacket(c, nullptr); });
		static_assert(!requires(Core& c) { I::EnqueueContextResult(c, nullptr, nullptr, 0); });
		static_assert(!requires(Core& c) { B::AcquireSession(c); });
	}.operator()<SessionCoreAccess, IOCoreAccess, BrokerCoreAccess>();
}

bool RUDPIOHandler::DoRecv(RUDPSession&) const
{
	[]<typename S, typename I, typename B, typename Core = MultiSocketRUDPCore>()
	{
		static_assert(!requires(Core& c) { c.AcquireSession(); });
		static_assert(!requires(Core& c) { S::SendPacket(c, nullptr); });
		static_assert(requires(Core& c) { I::EnqueueContextResult(c, nullptr, nullptr, 0); });
		static_assert(!requires(Core& c) { B::AcquireSession(c); });
	}.operator()<SessionCoreAccess, IOCoreAccess, BrokerCoreAccess>();
	return true;
}

void RUDPSessionBroker::Stop()
{
	[]<typename S, typename I, typename B, typename Core = MultiSocketRUDPCore>()
	{
		static_assert(!requires(Core& c) { c.AcquireSession(); });
		static_assert(!requires(Core& c) { S::SendPacket(c, nullptr); });
		static_assert(!requires(Core& c) { I::EnqueueContextResult(c, nullptr, nullptr, 0); });
		static_assert(requires(Core& c) { B::AcquireSession(c); });
	}.operator()<SessionCoreAccess, IOCoreAccess, BrokerCoreAccess>();
}
