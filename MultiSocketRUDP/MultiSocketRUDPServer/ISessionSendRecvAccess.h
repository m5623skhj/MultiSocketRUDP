#pragma once
#include <atomic>
#include <set>
#include <shared_mutex>
#include <winsock2.h>
#include <MSWSock.h>

struct RecvBuffer;
struct SendPacketInfo;
namespace MultiSocketRUDP { struct PacketSequenceSetKey; }
enum class IO_MODE : unsigned int;

class RUDPSession;

class ISessionSendRecvAccess
{
	friend class RUDPIOHandler;

public:
	virtual ~ISessionSendRecvAccess() = default;

private:
	// Keep completion accounting paired on every exit, including stale and failed IO.
	static void BeginIOCompletion(RUDPSession& session);
	static void CompleteIOCompletion(RUDPSession& session);

	// Buffer and queue references must not survive session reinitialization.
	[[nodiscard]]
	virtual SOCKET GetSocket(const RUDPSession& session) = 0;
	[[nodiscard]]
	virtual std::shared_mutex& GetSocketMutex(const RUDPSession& session) = 0;
	[[nodiscard]]
	virtual RecvBuffer& GetRecvBuffer(RUDPSession& session) = 0;
	[[nodiscard]]
	virtual RIO_RQ GetRecvRIORQ(const RUDPSession& session) = 0;
	[[nodiscard]]
	virtual std::atomic<IO_MODE>& GetSendIOMode(RUDPSession& session) = 0;
	virtual bool IsNothingToSend(RUDPSession& session) = 0;
	[[nodiscard]]
	virtual SendPacketInfo* TryGetFrontAndPop(RUDPSession& session) = 0;
	[[nodiscard]]
	virtual SendPacketInfo* TakeReservedSendPacketInfo(RUDPSession& session) = 0;
	virtual void SetReservedSendPacketInfo(RUDPSession& session, SendPacketInfo* info) = 0;
	[[nodiscard]]
	virtual size_t GetSendPacketInfoQueueSize(RUDPSession& session) = 0;
	[[nodiscard]]
	virtual char* GetRIOSendBuffer(RUDPSession& session) = 0;
	[[nodiscard]]
	virtual RIO_BUFFERID GetSendBufferId(const RUDPSession& session) = 0;
	[[nodiscard]]
	virtual RIO_RQ GetSendRIORQ(const RUDPSession& session) = 0;
	[[nodiscard]]
	virtual std::set<MultiSocketRUDP::PacketSequenceSetKey>& GetCachedSequenceSet(RUDPSession& session) = 0;
};
