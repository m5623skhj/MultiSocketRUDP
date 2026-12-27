#include "PreCompile.h"
#include "RUDPPacketProcessor.h"
#include "MultiSocketRUDPCore.h"
#include "RUDPSession.h"
#include "RUDPSessionManager.h"
#include "LogExtension.h"
#include "Logger.h"
#include "../Common/PacketCrypto/PacketCryptoHelper.h"
#include "ISessionPacketProcessingAccess.h"

#define DECODE_PACKET() \
    if (not PacketCryptoHelper::DecodePacket(recvPacket, sessionSalt, SESSION_SALT_SIZE, sessionKeyHandle, isCorePacket, direction)) \
    { break; } \
    else \
    { \
        const auto now = GetTickCount64(); \
        sessionAccess.RefreshLastRecvPacketTime(session, now); \
    }

RUDPPacketProcessor::RUDPPacketProcessor(RUDPSessionManager& inSessionManager
	, ISessionPacketProcessingAccess& inSessionAccess)
	: sessionManager(inSessionManager)
	, sessionAccess(inSessionAccess)
{
}

void RUDPPacketProcessor::ProcessByPacketType(RUDPSession& session, const sockaddr_in& clientAddr, NetBuffer& recvPacket)
{
    PACKET_TYPE packetType;
    recvPacket >> packetType;

    bool isCorePacket = true;
    auto direction = PACKET_DIRECTION::CLIENT_TO_SERVER;

    const auto sessionKeyHandle = sessionAccess.GetSessionKeyHandle(session);
	const auto sessionSalt = sessionAccess.GetSessionSalt(session);
	if (sessionKeyHandle == nullptr || sessionSalt == nullptr)
	{
		LOG_ERROR("Session key or salt is nullptr in RUDPPacketProcessor::ProcessByPacketType()");
		return;
	}
	
    switch (packetType)
    {
    case PACKET_TYPE::CONNECT_TYPE:
    {
        DECODE_PACKET()

        if (sessionAccess.TryConnect(session, recvPacket, clientAddr))
        {
			sessionManager.IncrementConnectedCount();
        }
        break;
    }
    case PACKET_TYPE::DISCONNECT_TYPE:
    {
        if (not sessionAccess.CanProcessPacket(session, clientAddr))
        {
            break;
        }
        DECODE_PACKET()

        sessionAccess.Disconnect(session, recvPacket);
        break;
    }
    case PACKET_TYPE::UNRELIABLE_SEND_TYPE:
    {
        if (not sessionAccess.CanProcessPacket(session, clientAddr))
        {
            break;
        }

        isCorePacket = false;
        direction = PACKET_DIRECTION::CLIENT_TO_SERVER_UNREL;
        DECODE_PACKET()
        if (not sessionAccess.OnUnreliablePacket(session, recvPacket))
        {
            session.DoDisconnect(DISCONNECT_REASON::BY_ERROR);
        }
        else
        {
            tps.fetch_add(1, std::memory_order_relaxed);
        }
        break;
    }
    case PACKET_TYPE::SEND_TYPE:
    {
        if (not sessionAccess.CanProcessPacket(session, clientAddr))
        {
            break;
        }
        isCorePacket = false;
        DECODE_PACKET()

        if (sessionAccess.OnRecvPacket(session, recvPacket))
        {
            tps.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            session.DoDisconnect(DISCONNECT_REASON::BY_ERROR);
        }
        break;
    }
    case PACKET_TYPE::SEND_REPLY_TYPE:
    case PACKET_TYPE::HEARTBEAT_REPLY_TYPE:
    {
        if (not sessionAccess.CanProcessPacket(session, clientAddr))
        {
            break;
        }

        direction = PACKET_DIRECTION::CLIENT_TO_SERVER_REPLY;
        DECODE_PACKET()

		sessionAccess.OnSendReply(session, recvPacket);
        break;
    }
    default:
        LOG_ERROR(std::format("Invalid packet type received: {}", static_cast<int>(packetType)));
        break;
    }
}

void RUDPPacketProcessor::OnRecvPacket(RUDPSession& session, NetBuffer& buffer, const std::span<const unsigned char> clientAddrBuffer)
{
	if (buffer.GetUseSize() < df_HEADER_SIZE)
	{
		return;
	}
	
    const int wireBytes = buffer.GetUseSize() + df_HEADER_SIZE;
    if (wireBytes > MAX_WIRE_PACKET_SIZE || buffer.GetUseSize() != GetPayloadLength(buffer))
    {
        PacketCryptoHelper::TraceRejectedReceiveSize(GetPayloadLength(buffer) + df_HEADER_SIZE, wireBytes);
        return;
    }

    if (clientAddrBuffer.size() < sizeof(sockaddr_in))
    {
        return;
    }

    sockaddr_in clientAddr;
    std::ignore = memcpy_s(&clientAddr, sizeof(clientAddr), clientAddrBuffer.data(), sizeof(clientAddr));
    ProcessByPacketType(session, clientAddr, buffer);
}

WORD RUDPPacketProcessor::GetPayloadLength(const NetBuffer& buffer)
{
    return MultiSocketRUDPCore::GetPayloadLength(buffer);
}

int32_t RUDPPacketProcessor::GetTPS() const
{
    return tps.load(std::memory_order_relaxed);
}

void RUDPPacketProcessor::ResetTPS()
{
    tps.store(0, std::memory_order_relaxed);
}
