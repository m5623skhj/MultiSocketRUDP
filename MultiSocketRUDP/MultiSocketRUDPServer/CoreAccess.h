#pragma once
#include "MultiSocketRUDPCore.h"

// 각 호출자가 소유 Core를 명시하고, 해당 역할에 허용된 연산만 호출합니다.
class SessionCoreAccess final
{
	friend class RUDPSession;

private:
	SessionCoreAccess() = delete;

	[[nodiscard]]
	static bool SendPacket(const MultiSocketRUDPCore& core, SendPacketInfo* info)
	{
		return core.SendPacket(info);
	}

	static void MarkSendPacketInfoErased(MultiSocketRUDPCore& core, SendPacketInfo* info, ThreadIdType threadId)
	{
		core.MarkSendPacketInfoErased(info, threadId);
	}

	[[nodiscard]]
	static RIO_EXTENSION_FUNCTION_TABLE GetRIOFunctionTable(const MultiSocketRUDPCore& core)
	{
		return core.GetRIOFunctionTable();
	}

	static void PushToDisconnectTargetSession(MultiSocketRUDPCore& core, RUDPSession& session)
	{
		core.PushToDisconnectTargetSession(session);
	}
};

class IOCoreAccess final
{
	friend class RUDPIOHandler;

private:
	IOCoreAccess() = delete;

	[[nodiscard]]
	static bool EnqueueContextResult(MultiSocketRUDPCore& core, const IOContext* context, NetBuffer* buffer, BYTE threadId)
	{
		return core.EnqueueContextResult(context, buffer, threadId);
	}
};

class BrokerCoreAccess final
{
	friend class RUDPSessionBroker;

private:
	BrokerCoreAccess() = delete;

	[[nodiscard]]
	static RUDPSession* AcquireSession(const MultiSocketRUDPCore& core)
	{
		return core.AcquireSession();
	}

	[[nodiscard]]
	static CONNECT_RESULT_CODE InitReserveSession(const MultiSocketRUDPCore& core, RUDPSession& session)
	{
		return core.InitReserveSession(session);
	}
};
