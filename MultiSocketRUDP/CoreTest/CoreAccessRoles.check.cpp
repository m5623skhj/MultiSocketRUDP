// Syntax-only test (/Zs). These member bodies exercise the actual caller's
// friend privileges and must never be linked into the test executable.
// One private operation per class detects class-wide friend grants, including
// grants on the Core itself that would bypass the role-specific classes.
#include "PreCompile.h"
#include "CoreAccess.h"
#include "RUDPIOHandler.h"
#include "RUDPSessionBroker.h"
#include "RIOManager.h"
#include "RUDPPacketProcessor.h"
#include <type_traits>
#include <utility>

// Expand inside each caller so requires evaluates its own friend privileges.
// Also guard individual operations that must stay private even without a new friend.
#define CHECK_SESSION_ACCESS(Expected) \
	[]<typename Session = RUDPSession, typename Impl = RUDPSessionAccess, \
		typename Rio = ISessionRIOInitAccess, typename Lifecycle = ISessionLifecycleAccess, \
		typename Packet = ISessionPacketProcessingAccess, typename IO = ISessionSendRecvAccess, \
		typename Reservation = ISessionReservationAccess>() \
	{ \
		static_assert(!requires(Session& s) { s.BeginIOCompletion(); }); \
		static_assert(!requires(Session& s) { s.CompleteIOCompletion(); }); \
		static_assert(!requires(Session& s, NetBuffer& b) { s.OnUnreliablePacket(b); }); \
		static_assert(!requires(Session& s) { s.GetSocketAddressInetRef(); }); \
		static_assert(std::is_same_v<decltype(std::declval<const Session&>().GetSocketAddressInet()), SOCKADDR_INET>); \
		static_assert(!requires(Impl& a, Session& s) { a.InitializeSession(s); }); \
		static_assert(!requires(Impl& a, Session& s, NetBuffer& b) { a.OnUnreliablePacket(s, b); }); \
		static_assert(!requires(Impl& a, Session& s, const unsigned char* key) { a.SetSessionKey(s, key); }); \
		static_assert(std::is_same_v<Expected, Rio> == requires(Rio& a, Session& s, \
			const RIO_EXTENSION_FUNCTION_TABLE& t, RIO_CQ q) { a.InitializeSessionRIO(s, t, q, q); }); \
		static_assert(std::is_same_v<Expected, Lifecycle> == requires(const Session& s, const MultiSocketRUDPCore& c) { Lifecycle::IsOwnedByCore(s, c); }); \
		static_assert(std::is_same_v<Expected, Lifecycle> == requires(Lifecycle& a, Session& s) { a.InitializeSession(s); }); \
		static_assert(std::is_same_v<Expected, Packet> == requires(Packet& a, Session& s, NetBuffer& b) { a.OnRecvPacket(s, b); }); \
		static_assert(std::is_same_v<Expected, Packet> == requires(Packet& a, Session& s, NetBuffer& b) { a.OnUnreliablePacket(s, b); }); \
		static_assert(std::is_same_v<Expected, IO> == requires(IO& a, Session& s) { a.GetSocket(s); }); \
		static_assert(std::is_same_v<Expected, IO> == requires(Session& s) { IO::BeginIOCompletion(s); }); \
		static_assert(std::is_same_v<Expected, IO> == requires(Session& s) { IO::CompleteIOCompletion(s); }); \
		static_assert(std::is_same_v<Expected, Reservation> == requires(Reservation& a, Session& s, const unsigned char* key) { a.SetSessionKey(s, key); }); \
		static_assert(std::is_same_v<Expected, Reservation> == requires(Reservation& a, Session& s) { a.SetSessionReservedTime(s, 0); }); \
	}()

namespace
{
	void CheckExternalSessionAccess()
	{
		CHECK_SESSION_ACCESS(void);
	}
}

void RIOManager::Shutdown()
{
	CHECK_SESSION_ACCESS(ISessionRIOInitAccess);
}

unsigned short RUDPSessionManager::GetUnusedSessionCount() const
{
	CHECK_SESSION_ACCESS(ISessionLifecycleAccess);
	return 0;
}

void RUDPPacketProcessor::ResetTPS()
{
	CHECK_SESSION_ACCESS(ISessionPacketProcessingAccess);
}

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
	CHECK_SESSION_ACCESS(ISessionSendRecvAccess);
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
	CHECK_SESSION_ACCESS(ISessionReservationAccess);
	[]<typename S, typename I, typename B, typename Core = MultiSocketRUDPCore>()
	{
		static_assert(!requires(Core& c) { c.AcquireSession(); });
		static_assert(!requires(Core& c) { S::SendPacket(c, nullptr); });
		static_assert(!requires(Core& c) { I::EnqueueContextResult(c, nullptr, nullptr, 0); });
		static_assert(requires(Core& c) { B::AcquireSession(c); });
	}.operator()<SessionCoreAccess, IOCoreAccess, BrokerCoreAccess>();
}

#undef CHECK_SESSION_ACCESS
