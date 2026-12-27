#pragma once
#include "ISessionRIOInitAccess.h"
#include "ISessionLifecycleAccess.h"
#include "ISessionPacketProcessingAccess.h"
#include "ISessionSendRecvAccess.h"
#include "ISessionReservationAccess.h"
#include <ws2tcpip.h>
#include <algorithm>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include "../Common/etc/CoreConstants.h"
#include "PacketSequenceSetKey.h"
#include "RecvBuffer.h"

class MockSessionAccess final
	: public ISessionRIOInitAccess
	, public ISessionLifecycleAccess
	, public ISessionPacketProcessingAccess
	, public ISessionSendRecvAccess
	, public ISessionReservationAccess
{
public:
    std::function<void()> afterQueueSizeRead;
    [[nodiscard]]
    bool InitializeSessionRIO(RUDPSession&, const RIO_EXTENSION_FUNCTION_TABLE&,
        const RIO_CQ&, const RIO_CQ&) override
    {
        ++initializeSessionRIOCount;
        return initializeSessionRIOReturn;
    }

    void SetSessionId(RUDPSession&, SessionIdType id) override { lastSetSessionId = id; }
    void SetThreadId(RUDPSession&, ThreadIdType id)  override { lastSetThreadId = id; }

    [[nodiscard]]
    SOCKET GetSocket(const RUDPSession&) override { return getSocketReturn; }
    [[nodiscard]]
    std::shared_mutex& GetSocketMutex(const RUDPSession&) override { return dummyMutex; }

    void RecvContextReset(RUDPSession&) override { ++recvContextResetCount; }
    [[nodiscard]]
    RecvBuffer& GetRecvBuffer(RUDPSession& session) override { return dummyRecvBuffer; }
    [[nodiscard]]
    RIO_RQ GetRecvRIORQ(const RUDPSession&) override { return recvRIORQReturn; }

    [[nodiscard]]
    std::atomic<IO_MODE>& GetSendIOMode(RUDPSession&) override { return dummyIOMode; }
    [[nodiscard]]
    bool IsNothingToSend(RUDPSession&) override { return isNothingToSendReturn; }
    [[nodiscard]]
    SendPacketInfo* TryGetFrontAndPop(RUDPSession&) override
    {
        if (not queuedSendPacketInfos.empty())
        {
            SendPacketInfo* front = queuedSendPacketInfos.front();
            queuedSendPacketInfos.pop_front();
            isNothingToSendReturn = queuedSendPacketInfos.empty() && reservedSendReturn == nullptr;
            return front;
        }

        return tryGetFrontReturn;
    }

    [[nodiscard]]
    SendPacketInfo* TakeReservedSendPacketInfo(RUDPSession&) override
    {
        SendPacketInfo* info = reservedSendReturn;
        reservedSendReturn = nullptr;
        isNothingToSendReturn = queuedSendPacketInfos.empty() && tryGetFrontReturn == nullptr;
        return info;
    }

    void SetReservedSendPacketInfo(RUDPSession&, SendPacketInfo* info) override
    {
        reservedSendReturn = info;
        isNothingToSendReturn = queuedSendPacketInfos.empty() && tryGetFrontReturn == nullptr && reservedSendReturn == nullptr;
    }

    [[nodiscard]]
    size_t GetSendPacketInfoQueueSize(RUDPSession&) override
    {
        const size_t count = queuedSendPacketInfos.empty() ? sendPacketInfoQueueSizeRet : queuedSendPacketInfos.size();
        if (afterQueueSizeRead)
        {
            afterQueueSizeRead();
        }

        return count;
    }

    [[nodiscard]]
    char* GetRIOSendBuffer(RUDPSession&) override { return dummySendBuffer; }
    [[nodiscard]]
    RIO_BUFFERID GetSendBufferId(const RUDPSession&) override { return sendBufferIdReturn; }
    [[nodiscard]]
    RIO_RQ GetSendRIORQ(const RUDPSession&) override { return sendRIORQReturn; }
    [[nodiscard]]
    std::set<MultiSocketRUDP::PacketSequenceSetKey>& GetCachedSequenceSet(RUDPSession&) override { return dummySeqSet; }

    [[nodiscard]]
    bool TryConnect(RUDPSession&, NetBuffer&, const sockaddr_in&) override
    {
        ++tryConnectCount;
        return tryConnectReturn;
    }

    [[nodiscard]]
    bool CanProcessPacket(const RUDPSession&, const sockaddr_in&) override { return canProcessReturn; }

    [[nodiscard]]
    bool OnRecvPacket(RUDPSession&, NetBuffer&) override
    {
        ++onRecvPacketCount;
        return onRecvPacketReturn;
    }

    [[nodiscard]]
    bool OnUnreliablePacket(RUDPSession&, NetBuffer&) override
    {
        ++onUnreliablePacketCount;
        return onUnreliablePacketReturn;
    }

	void RefreshLastRecvPacketTime(RUDPSession&, unsigned long long now) override
    {
        ++refreshLastRecvPacketTimeCount;
        lastRefreshTime = now;
    }

    void OnSendReply(RUDPSession&, NetBuffer&) override { ++onSendReplyCount; }
    void Disconnect(RUDPSession&, NetBuffer&) override { ++disconnectCount; }

    void SendHeartbeatPacket(RUDPSession&, const unsigned long long) override { ++sendHeartbeatCount; }
    [[nodiscard]]
    bool CheckReservedSessionTimeout(const RUDPSession&, unsigned long long) override
    {
        return checkReservedTimeoutReturn;
    }

    void AbortReservedSession(RUDPSession&) override { ++abortReservedCount; }
	void InitializeSession(RUDPSession&) override {}
    void SetSessionReservedTime(RUDPSession&, unsigned long long now) override
    {
        lastReservedTime = now;
    }

    [[nodiscard]]
    const unsigned char* GetSessionKey(const RUDPSession&) override { return dummyKey; }
    void SetSessionKey(RUDPSession&, const unsigned char* k) override
    {
        std::copy_n(k, sizeof(dummyKey), dummyKey);
    }

    [[nodiscard]]
    const unsigned char* GetSessionSalt(const RUDPSession&) override { return dummySalt; }
    void SetSessionSalt(RUDPSession&, const unsigned char* s) override
    {
        std::copy_n(s, sizeof(dummySalt), dummySalt);
    }

    [[nodiscard]]
    const BCRYPT_KEY_HANDLE& GetSessionKeyHandle(const RUDPSession&) override { return dummyKeyHandle; }
    void SetSessionKeyHandle(RUDPSession&, const BCRYPT_KEY_HANDLE& h) override { dummyKeyHandle = h; }
    [[nodiscard]]
	unsigned char* GetSessionKeyObjectBuffer(const RUDPSession&) override { return dummyKeyObjBuf; }
    void SetSessionKeyObjectBuffer(RUDPSession&, unsigned char*) override {}

    void GetServerPortAndSessionId(const RUDPSession&, PortType& outPort, SessionIdType& outId) override
    {
        outPort = portReturn;
        outId = sessionIdReturn;
    }

    void ResetCounts()
    {
        initializeSessionRIOCount = recvContextResetCount
            = tryConnectCount = onRecvPacketCount = onUnreliablePacketCount = onSendReplyCount
            = disconnectCount = sendHeartbeatCount = abortReservedCount
            = refreshLastRecvPacketTimeCount = 0;
    }

    bool initializeSessionRIOReturn = true;
    int  initializeSessionRIOCount = 0;

    bool tryConnectReturn = false;
    int tryConnectCount = 0;
    bool canProcessReturn = true;
    bool onRecvPacketReturn = true;
    int onRecvPacketCount = 0;
    bool onUnreliablePacketReturn = true;
    int onUnreliablePacketCount = 0;
    int onSendReplyCount = 0;
    int disconnectCount = 0;

    PortType portReturn = 0;
    SessionIdType sessionIdReturn = INVALID_SESSION_ID;

    std::atomic<IO_MODE> dummyIOMode{};
    bool isNothingToSendReturn = true;
    SendPacketInfo* tryGetFrontReturn = nullptr;
    std::deque<SendPacketInfo*> queuedSendPacketInfos;
    SendPacketInfo* reservedSendReturn = nullptr;
    size_t sendPacketInfoQueueSizeRet = 0;
    char dummySendBuffer[65536]{};
    RIO_BUFFERID sendBufferIdReturn = RIO_INVALID_BUFFERID;
    RIO_RQ sendRIORQReturn = RIO_INVALID_RQ;
    std::set<MultiSocketRUDP::PacketSequenceSetKey> dummySeqSet;
    mutable std::mutex dummySeqMutex;

    unsigned char dummyKey[SESSION_KEY_SIZE]{};
    unsigned char dummySalt[16]{};
    BCRYPT_KEY_HANDLE dummyKeyHandle = nullptr;
    unsigned char dummyKeyObjBuf[256]{};

    int sendHeartbeatCount = 0;
    int refreshLastRecvPacketTimeCount = 0;
    unsigned long long lastRefreshTime = 0;
    bool checkReservedTimeoutReturn = false;
    int abortReservedCount = 0;
    unsigned long long lastReservedTime = 0;

    SessionIdType lastSetSessionId = INVALID_SESSION_ID;
    ThreadIdType  lastSetThreadId = 0;

    SOCKET getSocketReturn = INVALID_SOCKET;
    mutable std::shared_mutex dummyMutex;

    int recvContextResetCount = 0;
    std::shared_ptr<IOContext> recvBufferContextReturn;
    RecvBuffer dummyRecvBuffer{};
    RIO_RQ recvRIORQReturn = RIO_INVALID_RQ;
};
