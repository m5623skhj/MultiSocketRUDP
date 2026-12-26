#include "PreCompile.h"
#include <gtest/gtest.h>

#include "RUDPIOHandler.h"
#include "MultiSocketRUDPCore.h"
#include "MultiSocketRUDPCoreTestAccess.h"
#include "../Common/etc/UtilFunc.h"
#include "IOContext.h"
#include "SendPacketInfo.h"
#include "RetransmissionScheduler.h"
#include "MockRIOManager.h"
#include "MockSessionDelegate.h"
#include "RUDPSessionTestAccess.h"
#ifndef LOG_ERROR
#define LOG_ERROR(...) ((void)0)
#endif
#include "../Common/PacketCrypto/PacketCryptoHelper.h"

// ============================================================
// 테스트용 최소 RUDPSession 서브클래스
//   - RUDPSession 생성자가 protected 이므로 파생 클래스가 필요
//   - MultiSocketRUDPCore 참조만 저장하고 실제 IO 초기화는 하지 않음
// ============================================================
class TestSession final : public RUDPSession
{
public:
    explicit TestSession(MultiSocketRUDPCore& inCore) : RUDPSession(inCore) {}
};

// ============================================================
// RUDPIOHandler 단위 테스트 픽스처
//
// 테스트 가능 범위:
//   [가능] IOCompleted — null context, OP_ERROR
//   [가능] IOCompleted OP_SEND 및 OP_RECV — 주입한 Core의 수신 큐 전달과 재게시 확인
//   [가능] IOCompleted OP_RECV/OP_SEND + null session — 잘못된 완료 거부
//   [가능] DoRecv — 각 guard 분기 (context null, 소켓 invalid, RIOReceiveEx 실패/성공)
//   [가능] DoSend — NothingToSend / IO_SENDING CAS 실패 / 빈 큐 경로
//
// 의존성:
//   MockRIOManager      - RIOReceiveEx / RIOSendEx 반환값 제어
//   MockSessionDelegate - 소켓, RecvContext, SendContext 등 제어
//   CTLSMemoryPool<IOContext> - IOContext 풀 (OP_SEND 테스트에서 직접 사용)
//   retransmissionSchedulers - 재전송 스케줄러 (threadId 0 전용)
// ============================================================
class RUDPIOHandlerTest : public ::testing::Test
{
protected:
    static constexpr BYTE        MAX_HOLDING_SIZE = 10;
    static constexpr BYTE        THREAD_ID = 0;
    static constexpr unsigned int RETRANSMIT_MS = 1000;

    void SetUp() override
    {
        auto scheduler = std::make_unique<RetransmissionScheduler>();
        scheduler->wakeEventHandle = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        retransmissionSchedulers.push_back(std::move(scheduler));

        handler = std::make_unique<RUDPIOHandler>(
            coreStub,
            mockRIO,
            mockDelegate,
            contextPool,
            retransmissionSchedulers,
            MAX_HOLDING_SIZE,
            RETRANSMIT_MS);
    }

    void TearDown() override
    {
        handler.reset();
        for (const auto& scheduler : retransmissionSchedulers)
        {
			if (scheduler != nullptr)
			{
				std::scoped_lock lock(scheduler->lock);
				while (not scheduler->heap.empty())
				{
					SendPacketInfo::Free(scheduler->heap.top().info);
					scheduler->heap.pop();
				}
			}

            if (scheduler != nullptr && scheduler->wakeEventHandle != NULL)
            {
                CloseHandle(scheduler->wakeEventHandle);
            }
        }
    }

    // ── 의존성 ──────────────────────────────────────────────
    MockRIOManager      mockRIO;
    MockSessionDelegate mockDelegate;
    CTLSMemoryPool<IOContext> contextPool{ 8, false };

    std::vector<std::unique_ptr<RetransmissionScheduler>> retransmissionSchedulers;

    // MultiSocketRUDPCore: StartServer() 없이 생성자만 호출 → 네트워크 미초기화
    MultiSocketRUDPCore coreStub{ L"", L"" };
    TestSession         session{ coreStub };
    std::unique_ptr<RUDPIOHandler> handler;

    // ── 헬퍼 ────────────────────────────────────────────────

    // DoRecv 가 RIOReceiveEx 까지 도달할 수 있도록 context 와 소켓을 준비
    void SetupValidRecvContext()
    {
        mockDelegate.recvBufferContextReturn = std::make_shared<IOContext>();
		mockDelegate.recvBufferContextReturn->InitContext(session.GetSessionId(), RIO_OPERATION_TYPE::OP_RECV);
		mockDelegate.recvBufferContextReturn->session = &session;
		mockDelegate.recvBufferContextReturn->ownerRecvBuffer = &mockDelegate.dummyRecvBuffer;
        mockDelegate.dummyRecvBuffer.ReleaseRecvContext(mockDelegate.recvBufferContextReturn.get());
        mockDelegate.getSocketReturn = SOCKET(1);
    }

    // IOCompleted OP_SEND 테스트에서 사용할 context 를 pool 에서 할당
    // ※ SendIOCompleted 내부에서 contextPool.Free(ctx) 를 호출하므로
    //    반환된 포인터를 테스트 코드에서 별도로 Free 해서는 안 된다
    IOContext* AllocSendContext()
    {
        IOContext* ctx = contextPool.Alloc();
        EXPECT_NE(ctx, nullptr);
        ctx->InitContext(INVALID_SESSION_ID, RIO_OPERATION_TYPE::OP_SEND);
        ctx->session = &session;
        return ctx;
    }

    SendPacketInfo* AllocSendPacketInfo(const PacketSequence sequence = 1)
    {
        NetBuffer* buffer = NetBuffer::Alloc();
        SendPacketInfo* info = sendPacketInfoPool->Alloc();
        EXPECT_NE(buffer, nullptr);
        EXPECT_NE(info, nullptr);
        info->Initialize(nullptr, 0, buffer, sequence, false);
        return info;
    }

	SendPacketInfo* AllocSerializedSendPacketInfo(
		const PacketSequence sequence = 1,
		const bool isReplyType = false)
	{
		SendPacketInfo* info = AllocSendPacketInfo(sequence);
		if (info != nullptr)
		{
			*info->buffer << static_cast<BYTE>(sequence);
			PacketCryptoHelper::SetHeader(*info->buffer);
			info->isReplyType = isReplyType;
		}

		return info;
	}

	void SetupValidSendPath()
	{
		mockDelegate.isNothingToSendReturn = false;
		mockDelegate.getSocketReturn = static_cast<SOCKET>(1);
		mockDelegate.sendBufferIdReturn = reinterpret_cast<RIO_BUFFERID>(2);
		mockDelegate.sendRIORQReturn = reinterpret_cast<RIO_RQ>(3);
		mockRIO.rioSendExReturn = true;
	}

	void CompleteOutstandingSend()
	{
		ASSERT_NE(mockRIO.lastSendRequestContext, nullptr);
		IOContext* context = static_cast<IOContext*>(mockRIO.lastSendRequestContext);
		ASSERT_TRUE(handler->IOCompleted(context, 0, THREAD_ID));
		mockRIO.lastSendRequestContext = nullptr;
	}
};

// ============================================================
// 1. 핸들러 생성 / 소멸 안전성
// ============================================================

TEST_F(RUDPIOHandlerTest, Handler_CreateAndDestroy_NoCrash)
{
    std::vector<std::unique_ptr<RetransmissionScheduler>> localSchedulers;
    auto scheduler = std::make_unique<RetransmissionScheduler>();
    scheduler->wakeEventHandle = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    HANDLE wakeEventHandle = scheduler->wakeEventHandle;
    localSchedulers.push_back(std::move(scheduler));

    MockRIOManager      localRIO;
    MockSessionDelegate localDelegate;
    CTLSMemoryPool<IOContext> localPool{ 2, false };

    EXPECT_NO_THROW({
        RUDPIOHandler localHandler(
            coreStub, localRIO, localDelegate, localPool,
            localSchedulers,
            MAX_HOLDING_SIZE, RETRANSMIT_MS);
        });

    if (wakeEventHandle != NULL)
    {
        CloseHandle(wakeEventHandle);
    }
}

// ============================================================
// 2. IOCompleted — null context
// ============================================================

TEST_F(RUDPIOHandlerTest, RetransmissionScheduler_PushAddsReferenceAndSignalsWakeEvent)
{
    SendPacketInfo* info = AllocSendPacketInfo();

    auto& scheduler = *retransmissionSchedulers[THREAD_ID];
    {
        std::scoped_lock lock(scheduler.lock);
        PushRetransmissionSchedule(scheduler, *info, std::chrono::steady_clock::now());
        ASSERT_EQ(scheduler.heap.size(), 1);
        EXPECT_EQ(scheduler.heap.top().info, info);
        EXPECT_EQ(scheduler.heap.top().version, info->scheduleVersion);
    }

    EXPECT_TRUE(SignalRetransmissionWakeEvent(scheduler));
    EXPECT_EQ(info->refCount.load(std::memory_order_acquire), 2);
    EXPECT_EQ(WaitForSingleObject(scheduler.wakeEventHandle, 0), WAIT_OBJECT_0);

    {
        std::scoped_lock lock(scheduler.lock);
        SendPacketInfo::Free(scheduler.heap.top().info);
        scheduler.heap.pop();
    }

    SendPacketInfo::Free(info);
}

TEST_F(RUDPIOHandlerTest, RetransmissionScheduler_RequeueMarksOlderHeapEntryStaleByVersion)
{
    SendPacketInfo* info = AllocSendPacketInfo();
    auto& scheduler = *retransmissionSchedulers[THREAD_ID];

    {
        std::scoped_lock lock(scheduler.lock);
        PushRetransmissionSchedule(scheduler, *info, std::chrono::steady_clock::now());
        PushRetransmissionSchedule(scheduler, *info, std::chrono::steady_clock::now());
    }

    size_t staleCount = 0;
    size_t currentCount = 0;
    {
        std::scoped_lock lock(scheduler.lock);
        ASSERT_EQ(scheduler.heap.size(), 2);
        while (not scheduler.heap.empty())
        {
            const auto entry = scheduler.heap.top();
            scheduler.heap.pop();
            if (entry.version == entry.info->scheduleVersion)
            {
                ++currentCount;
            }
            else
            {
                ++staleCount;
            }

            SendPacketInfo::Free(entry.info);
        }
    }

    EXPECT_EQ(staleCount, 1);
    EXPECT_EQ(currentCount, 1);
    SendPacketInfo::Free(info);
}

TEST_F(RUDPIOHandlerTest, RetransmissionScheduler_ErasedPacketEntryReturnsHeapReference)
{
    SendPacketInfo* info = AllocSendPacketInfo();
    auto& scheduler = *retransmissionSchedulers[THREAD_ID];

    {
        std::scoped_lock lock(scheduler.lock);
        PushRetransmissionSchedule(scheduler, *info, std::chrono::steady_clock::now());
        info->isErasedPacketInfo.store(true, std::memory_order_release);
    }

    {
        std::scoped_lock lock(scheduler.lock);
        ASSERT_EQ(scheduler.heap.size(), 1);
        SendPacketInfo* erasedInfo = scheduler.heap.top().info;
        scheduler.heap.pop();
        EXPECT_TRUE(erasedInfo->isErasedPacketInfo.load(std::memory_order_acquire));
        SendPacketInfo::Free(erasedInfo);
    }

    EXPECT_EQ(info->refCount.load(std::memory_order_acquire), 1);
    SendPacketInfo::Free(info);
}

TEST_F(RUDPIOHandlerTest, IOCompleted_NullContext_ReturnsFalse)
{
    EXPECT_FALSE(handler->IOCompleted(nullptr, 0, THREAD_ID));
}

TEST_F(RUDPIOHandlerTest, IOCompleted_NullContext_NeverTouchesMocks)
{
    std::ignore = handler->IOCompleted(nullptr, 0, THREAD_ID);

    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 0);
    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
    EXPECT_EQ(mockDelegate.onRecvPacketCount, 0);
}

TEST_F(RUDPIOHandlerTest, IOCompleted_RecvContextWithNullSessionReturnsFalse)
{
	IOContext context;
	context.InitContext(INVALID_SESSION_ID, RIO_OPERATION_TYPE::OP_RECV);
	context.session = nullptr;

	EXPECT_FALSE(handler->IOCompleted(&context, 0, THREAD_ID));
	EXPECT_EQ(mockRIO.rioReceiveExCallCount, 0);
}

TEST_F(RUDPIOHandlerTest, IOCompleted_SendContextWithNullSessionReturnsFalse)
{
	IOContext context;
	context.InitContext(INVALID_SESSION_ID, RIO_OPERATION_TYPE::OP_SEND);
	context.session = nullptr;

	EXPECT_FALSE(handler->IOCompleted(&context, 0, THREAD_ID));
	EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// ============================================================
// 3. IOCompleted — OP_ERROR 타입
//    default 분기로 빠져 false 를 반환해야 한다
//    ※ OP_ERROR 분기에서는 session 에 접근하지 않으므로
//       session 을 함께 전달해도 안전하다
// ============================================================

TEST_F(RUDPIOHandlerTest, IOCompleted_OpError_ReturnsFalse)
{
    IOContext ctx;
    ctx.InitContext(INVALID_SESSION_ID, RIO_OPERATION_TYPE::OP_ERROR);
    ctx.session = &session;

    EXPECT_FALSE(handler->IOCompleted(&ctx, 0, THREAD_ID));
}

TEST_F(RUDPIOHandlerTest, IOCompleted_OpError_NeverCallsRIO)
{
    IOContext ctx;
    ctx.InitContext(INVALID_SESSION_ID, RIO_OPERATION_TYPE::OP_ERROR);
    ctx.session = &session;

    std::ignore = handler->IOCompleted(&ctx, 0, THREAD_ID);

    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 0);
    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// ============================================================
// 4. IOCompleted — OP_SEND (SendIOCompleted 경로)
//
// SendIOCompleted 흐름:
//   ① session null 검사 (통과)
//   ② IO 모드를 IO_NONE_SENDING 으로 강제 복구
//   ③ session.IsReleasing() 검사
//   ④ DoSend(session, threadId) 호출
//   ⑤ contextPool.Free(context) — 풀에서 할당한 context 를 내부에서 해제
//
// ※ context 는 반드시 contextPool.Alloc() 으로 할당해야 한다.
//   SendIOCompleted 내부의 contextPool.Free(context) 가 정상 동작하고,
//   테스트 코드에서 ctx 를 별도로 Free 하면 double-free 가 된다.
// ============================================================

TEST_F(RUDPIOHandlerTest, IOCompleted_OpSend_NothingToSend_ReturnsTrue)
{
    IOContext* ctx = AllocSendContext();
    mockDelegate.isNothingToSendReturn = true;

    // ctx 는 SendIOCompleted 내부에서 해제된다 — 이후 접근 금지
    EXPECT_TRUE(handler->IOCompleted(ctx, 0, THREAD_ID));
}

TEST_F(RUDPIOHandlerTest, IOCompleted_OpSend_NothingToSend_RioSendExNotCalled)
{
    IOContext* ctx = AllocSendContext();
    mockDelegate.isNothingToSendReturn = true;
    mockRIO.rioSendExCallCount = 0;

    std::ignore = handler->IOCompleted(ctx, 0, THREAD_ID);

    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// DoSend 의 emptyQueue 경로 (isNothingToSend=false, 큐 empty)
// → MakeSendContext 가 호출되어 context 를 pool 에서 내부 할당·해제한 뒤
//   totalSendSize=0 이므로 TryRIOSend 를 호출하지 않고 true 반환
TEST_F(RUDPIOHandlerTest, IOCompleted_OpSend_EmptyQueue_ReturnsTrue)
{
    IOContext* ctx = AllocSendContext();
    mockDelegate.isNothingToSendReturn = false;
    mockDelegate.sendPacketInfoQueueSizeRet = 0;
    mockDelegate.reservedSendReturn = nullptr;

    EXPECT_TRUE(handler->IOCompleted(ctx, 0, THREAD_ID));
    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// IOCompleted OP_SEND 연속 호출 — 각 호출마다 context 를 pool 에서 별도로 할당
TEST_F(RUDPIOHandlerTest, IOCompleted_OpSend_MultipleCalls_AllReturnTrue)
{
    mockDelegate.isNothingToSendReturn = true;

    for (int i = 0; i < 3; ++i)
    {
        IOContext* ctx = AllocSendContext();
        EXPECT_TRUE(handler->IOCompleted(ctx, 0, THREAD_ID))
            << "Failed on iteration " << i;
    }

    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// ============================================================
// 5. DoRecv — free recv context 없음
//    슬롯 방식에서는 모든 슬롯이 in-flight 상태(free 큐가 빈 상태)가
//    정상이므로, 게시 없이 true를 반환해야 한다
// ============================================================

TEST_F(RUDPIOHandlerTest, DoRecv_NoFreeRecvContext_PostsNothingAndReturnsTrue)
{
    mockDelegate.getSocketReturn = SOCKET(1);
    mockRIO.rioReceiveExCallCount = 0;

    EXPECT_TRUE(handler->DoRecv(session));
    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 0);
}

// ============================================================
// 6. DoRecv — INVALID_SOCKET
// ============================================================

TEST_F(RUDPIOHandlerTest, DoRecv_InvalidSocket_ReturnsFalse)
{
    mockDelegate.recvBufferContextReturn = std::make_shared<IOContext>();
    mockDelegate.getSocketReturn = INVALID_SOCKET;

    EXPECT_FALSE(handler->DoRecv(session));
}

TEST_F(RUDPIOHandlerTest, DoRecv_InvalidSocket_NeverCallsRIOReceiveEx)
{
    mockDelegate.recvBufferContextReturn = std::make_shared<IOContext>();
    mockDelegate.getSocketReturn = INVALID_SOCKET;
    mockRIO.rioReceiveExCallCount = 0;

    std::ignore = handler->DoRecv(session);

    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 0);
}

// ============================================================
// 7. DoRecv — RIOReceiveEx 실패
// ============================================================

TEST_F(RUDPIOHandlerTest, DoRecv_RIOReceiveExFails_ReturnsFalse)
{
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = false;

    EXPECT_FALSE(handler->DoRecv(session));
}

TEST_F(RUDPIOHandlerTest, DoRecv_RIOReceiveExFails_CallsRIOReceiveExOnce)
{
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = false;
    mockRIO.rioReceiveExCallCount = 0;

    std::ignore = handler->DoRecv(session);

    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 1);
}

// ------------------------------------------------------------
// 해제 중인 세션에는 새 RIO Receive를 게시하거나 outstanding 수를 증가시키지 않는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, DoRecv_ReleasingSessionDoesNotPostReceive)
{
    SetupValidRecvContext();
    RUDPSessionBehaviorAccess::SetReleasing(session);
    RUDPSessionBehaviorAccess::SetReleasing(session);

    EXPECT_TRUE(handler->DoRecv(session));
    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 0);
    EXPECT_EQ(mockDelegate.dummyRecvBuffer.outstandingRecvIo.load(), 0u);
}

// ------------------------------------------------------------
// RIOReceiveEx 게시 실패 시 선점한 outstanding 수신 I/O 카운터를 되돌리는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, DoRecv_RIOReceiveExFails_RollsBackOutstandingCount)
{
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = false;

    EXPECT_FALSE(handler->DoRecv(session));
    EXPECT_EQ(mockDelegate.dummyRecvBuffer.outstandingRecvIo.load(), 0u);
}

// ============================================================
// 8. DoRecv — 정상 경로
// ============================================================

TEST_F(RUDPIOHandlerTest, DoRecv_AllConditionsMet_ReturnsTrue)
{
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = true;

    EXPECT_TRUE(handler->DoRecv(session));
}

TEST_F(RUDPIOHandlerTest, DoRecv_Success_CallsRIOReceiveExExactlyOnce)
{
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = true;
    mockRIO.rioReceiveExCallCount = 0;

    std::ignore = handler->DoRecv(session);

    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 1);
}

// ------------------------------------------------------------
// 수신 게시 성공 시 현재 세션 generation을 저장하고 outstanding 수신 I/O를 추적하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, DoRecv_Success_CapturesGenerationAndTracksOutstandingReceive)
{
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = true;

    ASSERT_TRUE(handler->DoRecv(session));
    EXPECT_EQ(mockDelegate.recvBufferContextReturn->ownerSessionGeneration, session.GetSessionGeneration());
    EXPECT_EQ(mockDelegate.dummyRecvBuffer.outstandingRecvIo.load(), 1u);
}

TEST_F(RUDPIOHandlerTest, IOCompleted_QueuesReceiveOnInjectedCoreAndRepostsSlot)
{
    ASSERT_TRUE(MultiSocketRUDPCoreTestAccess::InitializeRecvLogic(coreStub));
    auto cleanup = Util::MakeScopeExit([this] { MultiSocketRUDPCoreTestAccess::CleanupSessionRelease(coreStub); });
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = true;
    auto& recvBuffer = mockDelegate.dummyRecvBuffer;
    IOContext* context = mockDelegate.recvBufferContextReturn.get();
    char frame[df_HEADER_SIZE]{};
    context->recvDataBuffer = frame;

    ASSERT_TRUE(handler->DoRecv(session));
    ASSERT_TRUE(handler->IOCompleted(context, sizeof(frame), THREAD_ID));
    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 2);
    EXPECT_EQ(recvBuffer.outstandingRecvIo.load(), 1u);
    EXPECT_EQ(recvBuffer.pendingRecvLogic.load(), 1u);

    // 재게시한 수신을 취소하고 패킷 해석 없이 동일 Core의 완료 큐를 비웁니다.
    RUDPSessionBehaviorAccess::SetReleasing(session);
    EXPECT_TRUE(handler->IOCompleted(context, 0, THREAD_ID, WSA_OPERATION_ABORTED));
    MultiSocketRUDPCoreTestAccess::ProcessRecvQueue(coreStub);
    EXPECT_EQ(recvBuffer.pendingRecvLogic.load(), 0u);
    EXPECT_EQ(recvBuffer.outstandingRecvIo.load(), 0u);
    EXPECT_EQ(recvBuffer.AcquireFreeRecvContext(), context);
}

// ------------------------------------------------------------
// 수신 완료 오류가 컨텍스트 슬롯과 outstanding 카운터를 모두 반환하여 drain을 허용하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, IOCompleted_RecvErrorReleasesSlotAndOutstandingCount)
{
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = true;
    IOContext* context = mockDelegate.recvBufferContextReturn.get();
    ASSERT_TRUE(handler->DoRecv(session));

    EXPECT_TRUE(handler->IOCompleted(context, 0, THREAD_ID, WSA_OPERATION_ABORTED));
    EXPECT_EQ(mockDelegate.dummyRecvBuffer.outstandingRecvIo.load(), 0u);
    EXPECT_EQ(mockDelegate.dummyRecvBuffer.AcquireFreeRecvContext(), context);
    EXPECT_TRUE(RUDPSessionBehaviorAccess::CanFinalizeIO(session));
}

// ------------------------------------------------------------
// 이전 generation의 수신 완료가 현재 세션에 새 수신을 게시하지 않고 원래 자원만 정리하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, IOCompleted_StaleRecvCompletionOnlyReleasesOriginalReceive)
{
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = true;
    IOContext* context = mockDelegate.recvBufferContextReturn.get();
    ASSERT_TRUE(handler->DoRecv(session));
    ++context->ownerSessionGeneration;

    EXPECT_TRUE(handler->IOCompleted(context, 0, THREAD_ID));
    EXPECT_EQ(mockDelegate.dummyRecvBuffer.outstandingRecvIo.load(), 0u);
    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 1);
    EXPECT_TRUE(RUDPSessionBehaviorAccess::CanFinalizeIO(session));
}

// ------------------------------------------------------------
// 이전 generation의 송신 완료가 재사용된 현재 세션의 송신 모드를 변경하지 않는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, IOCompleted_StaleSendCompletionDoesNotChangeCurrentSendMode)
{
    IOContext* context = AllocSendContext();
    context->ownerSessionId = session.GetSessionId();
    context->ownerSessionGeneration = session.GetSessionGeneration() + 1;
    mockDelegate.dummyIOMode.store(IO_MODE::IO_SENDING);

    EXPECT_TRUE(handler->IOCompleted(context, 0, THREAD_ID));
    EXPECT_EQ(mockDelegate.dummyIOMode.load(), IO_MODE::IO_SENDING);
}

// ============================================================
// 9. DoRecv — 반복 / 상태 전환 안전성
// ============================================================

TEST_F(RUDPIOHandlerTest, DoRecv_RepeatedSuccessfulCalls_CountAccumulates)
{
    SetupValidRecvContext();
    mockRIO.rioReceiveExReturn = true;
    mockRIO.rioReceiveExCallCount = 0;

    for (int i = 0; i < 5; ++i)
    {
        EXPECT_TRUE(handler->DoRecv(session)) << "Failed on iteration " << i;
        mockDelegate.dummyRecvBuffer.CompleteRecvIo();
        mockDelegate.dummyRecvBuffer.ReleaseRecvContext(mockDelegate.recvBufferContextReturn.get());
    }

    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 5);
}

TEST_F(RUDPIOHandlerTest, DoRecv_FailThenSuccess_ReturnsCorrectly)
{
    SetupValidRecvContext();

    mockRIO.rioReceiveExReturn = false;
    EXPECT_FALSE(handler->DoRecv(session));

    mockRIO.rioReceiveExReturn = true;
    EXPECT_TRUE(handler->DoRecv(session));

    EXPECT_EQ(mockRIO.rioReceiveExCallCount, 2);
}

// ============================================================
// 10. DoSend — IsNothingToSend == true
//     RIOSendEx 를 호출하지 않고 true 반환
// ============================================================

TEST_F(RUDPIOHandlerTest, DoSend_NothingToSend_ReturnsTrue)
{
    mockDelegate.isNothingToSendReturn = true;

    EXPECT_TRUE(handler->DoSend(session, THREAD_ID));
}

TEST_F(RUDPIOHandlerTest, DoSend_NothingToSend_NeverCallsRIOSendEx)
{
    mockDelegate.isNothingToSendReturn = true;
    mockRIO.rioSendExCallCount = 0;

    std::ignore = handler->DoSend(session, THREAD_ID);

    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// NothingToSend 경로는 IO_NONE_SENDING 으로 모드를 복구한다.
// 복구가 올바르게 동작하면 두 번째 호출에서도 CAS 가 성공해 true 를 반환해야 한다.
TEST_F(RUDPIOHandlerTest, DoSend_NothingToSend_IOModeRestoredBetweenCalls)
{
    mockDelegate.isNothingToSendReturn = true;

    EXPECT_TRUE(handler->DoSend(session, THREAD_ID));
    EXPECT_TRUE(handler->DoSend(session, THREAD_ID));
    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// ============================================================
// 11. DoSend — IO_SENDING 상태에서 CAS 실패
//     이미 다른 스레드가 전송 중인 상황을 시뮬레이션
//     while 루프를 즉시 break 하고 true 를 반환해야 한다
// ============================================================

TEST_F(RUDPIOHandlerTest, DoSend_AlreadyInSendingMode_ReturnsTrueWithoutCallingRIO)
{
    // IO_SENDING 상태를 직접 설정 → CAS(IO_NONE_SENDING → IO_SENDING) 실패
    mockDelegate.dummyIOMode.store(IO_MODE::IO_SENDING, std::memory_order_relaxed);
    mockRIO.rioSendExCallCount = 0;

    EXPECT_TRUE(handler->DoSend(session, THREAD_ID));
    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// IO_SENDING 상태에서는 IsNothingToSend 조차 호출하지 않아야 한다
TEST_F(RUDPIOHandlerTest, DoSend_AlreadyInSendingMode_NeverChecksNothingToSend)
{
    // isNothingToSendReturn 을 false 로 해 두어도 CAS 실패로 즉시 break
    mockDelegate.dummyIOMode.store(IO_MODE::IO_SENDING, std::memory_order_relaxed);
    mockDelegate.isNothingToSendReturn = false;

    // RIOSendEx 가 호출되지 않으면 올바르게 break 한 것
    EXPECT_TRUE(handler->DoSend(session, THREAD_ID));
    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// ============================================================
// 12. DoSend — 빈 큐 경로 (IsNothingToSend==false, 큐 실제로 비어 있음)
//     MakeSendContext 를 호출하지만 totalSendSize==0 → context nullptr
//     → TryRIOSend 미호출, true 반환
// ============================================================

TEST_F(RUDPIOHandlerTest, DoSend_EmptyQueue_ReturnsTrue)
{
    mockDelegate.isNothingToSendReturn = false;
    mockDelegate.sendPacketInfoQueueSizeRet = 0;
    mockDelegate.reservedSendReturn = nullptr;

    EXPECT_TRUE(handler->DoSend(session, THREAD_ID));
}

TEST_F(RUDPIOHandlerTest, DoSend_EmptyQueue_NeverCallsRIOSendEx)
{
    mockDelegate.isNothingToSendReturn = false;
    mockDelegate.sendPacketInfoQueueSizeRet = 0;
    mockDelegate.reservedSendReturn = nullptr;
    mockRIO.rioSendExCallCount = 0;

    std::ignore = handler->DoSend(session, THREAD_ID);

    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// 빈 큐 경로도 IO 모드를 복구하므로 반복 호출이 안전해야 한다
TEST_F(RUDPIOHandlerTest, DoSend_EmptyQueue_RepeatedCalls_AllReturnTrue)
{
    mockDelegate.isNothingToSendReturn = false;
    mockDelegate.sendPacketInfoQueueSizeRet = 0;
    mockDelegate.reservedSendReturn = nullptr;

    for (int i = 0; i < 5; ++i)
    {
        EXPECT_TRUE(handler->DoSend(session, THREAD_ID)) << "Failed on iteration " << i;
    }

    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// ============================================================
// 13. DoSend — 경로 교차 반복 안전성
//     NothingToSend 경로와 빈 큐 경로를 번갈아 호출해도 크래시 없음
// ============================================================

TEST_F(RUDPIOHandlerTest, DoSend_AlternatingPaths_NoCrash)
{
    for (int i = 0; i < 6; ++i)
    {
        if (i % 2 == 0)
        {
            mockDelegate.isNothingToSendReturn = true;
        }
        else
        {
            mockDelegate.isNothingToSendReturn = false;
            mockDelegate.sendPacketInfoQueueSizeRet = 0;
            mockDelegate.reservedSendReturn = nullptr;
        }

        EXPECT_TRUE(handler->DoSend(session, THREAD_ID)) << "Failed on iteration " << i;
    }

    EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
}

// ------------------------------------------------------------
// 일반 데이터 패킷이 송신 스트림으로 구성되고 재전송 예약 후 RIO에 게시되는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, DoSend_DataPacketBuildsStreamSchedulesRetransmissionAndPostsRIO)
{
	SetupValidSendPath();
	SendPacketInfo* info = AllocSerializedSendPacketInfo(7);
	ASSERT_NE(info, nullptr);
	mockDelegate.queuedSendPacketInfos.push_back(info);

	ASSERT_TRUE(handler->DoSend(session, THREAD_ID));

	EXPECT_EQ(mockRIO.rioSendExCallCount, 1);
	EXPECT_EQ(mockRIO.lastSendRequestQueue, mockDelegate.sendRIORQReturn);
	EXPECT_EQ(mockRIO.lastSendBufferId, mockDelegate.sendBufferIdReturn);
	EXPECT_EQ(mockRIO.lastSendLength, df_HEADER_SIZE + 1);
	EXPECT_NE(mockRIO.lastSendRemoteAddress, nullptr);
	EXPECT_EQ(mockDelegate.GetSendIOMode(session).load(), IO_MODE::IO_SENDING);
	{
		std::scoped_lock lock(retransmissionSchedulers[THREAD_ID]->lock);
		ASSERT_EQ(retransmissionSchedulers[THREAD_ID]->heap.size(), 1u);
		EXPECT_EQ(retransmissionSchedulers[THREAD_ID]->heap.top().info->sendPacketSequence, 7);
	}

	CompleteOutstandingSend();
	EXPECT_EQ(mockDelegate.GetSendIOMode(session).load(), IO_MODE::IO_NONE_SENDING);
}

TEST_F(RUDPIOHandlerTest, DoSend_SplitsBatchAtWireLimitAndSendsReservedFrameOnCompletion)
{
	SetupValidSendPath();
	for (PacketSequence sequence : { PacketSequence{1}, PacketSequence{2} })
	{
		auto* info = AllocSendPacketInfo(sequence);
		ASSERT_NE(info, nullptr);
		std::string body(MAX_WIRE_PACKET_SIZE - df_HEADER_SIZE, static_cast<char>(sequence));
		info->buffer->WriteBuffer(body.data(), static_cast<int>(body.size()));
		PacketCryptoHelper::SetHeader(*info->buffer);
		mockDelegate.queuedSendPacketInfos.push_back(info);
	}

	ASSERT_TRUE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.rioSendExCallCount, 1);
	EXPECT_EQ(mockRIO.lastSendLength, MAX_WIRE_PACKET_SIZE);
	ASSERT_NE(mockDelegate.reservedSendReturn, nullptr);
	EXPECT_EQ(mockDelegate.reservedSendReturn->sendPacketSequence, 2);
	EXPECT_FALSE(mockDelegate.IsNothingToSend(session));
	// Completing the first RIO write immediately posts the reserved frame.
	auto* firstContext = static_cast<IOContext*>(mockRIO.lastSendRequestContext);
	mockRIO.lastSendRequestContext = nullptr;
	ASSERT_TRUE(handler->IOCompleted(firstContext, 0, THREAD_ID));
	EXPECT_EQ(mockRIO.rioSendExCallCount, 2);
	EXPECT_EQ(mockRIO.lastSendLength, MAX_WIRE_PACKET_SIZE);
	EXPECT_EQ(mockDelegate.reservedSendReturn, nullptr);
	EXPECT_TRUE(mockDelegate.queuedSendPacketInfos.empty());
	CompleteOutstandingSend();
	EXPECT_TRUE(mockDelegate.IsNothingToSend(session));
}

TEST_F(RUDPIOHandlerTest, DoSend_ErasedPacketDoesNotPostStaleBufferContents)
{
	SetupValidSendPath();
	memset(mockDelegate.dummySendBuffer, 0x5A, sizeof(mockDelegate.dummySendBuffer));
	SendPacketInfo* erased = AllocSerializedSendPacketInfo(9);
	ASSERT_NE(erased, nullptr);
	erased->AddRefCount();
	std::unique_ptr<SendPacketInfo, decltype(&SendPacketInfo::Free)> retained(erased, &SendPacketInfo::Free);
	mockDelegate.queuedSendPacketInfos.push_back(erased);
	// Model an ACK arriving after retransmission was queued, before stream assembly.
	erased->isErasedPacketInfo.store(true, std::memory_order_release);

	EXPECT_TRUE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
	EXPECT_EQ(mockRIO.lastSendLength, 0u);
	EXPECT_EQ(mockDelegate.GetSendIOMode(session).load(), IO_MODE::IO_NONE_SENDING);
	EXPECT_TRUE(mockDelegate.queuedSendPacketInfos.empty());
	EXPECT_TRUE(retransmissionSchedulers[THREAD_ID]->heap.empty());
	EXPECT_EQ(erased->refCount.load(), 1);
	EXPECT_EQ(mockDelegate.dummySendBuffer[0], 0x5A);
	if (mockRIO.lastSendRequestContext != nullptr)
	{
		CompleteOutstandingSend();
	}
}

TEST_F(RUDPIOHandlerTest, DoSend_ErasedPacketLeavesNoGapOrTrailingBytesInPostedStream)
{
	// Exercise cancellation at the beginning, middle, and end of a batch.
	for (int erasedIndex = 0; erasedIndex < 3; ++erasedIndex)
	{
		SCOPED_TRACE(erasedIndex);
		SetupValidSendPath();
		mockRIO.ResetCounts();
		memset(mockDelegate.dummySendBuffer, 0x5A, sizeof(mockDelegate.dummySendBuffer));
		std::vector<char> expected;
		for (int index = 0; index < 3; ++index)
		{
			SendPacketInfo* info = AllocSerializedSendPacketInfo(20 + erasedIndex * 3 + index);
			ASSERT_NE(info, nullptr);
			mockDelegate.queuedSendPacketInfos.push_back(info);
			if (index == erasedIndex)
			{
				info->isErasedPacketInfo.store(true, std::memory_order_release);
			}
			else
			{
				const char* data = info->buffer->GetReadBufferPtr();
				expected.insert(expected.end(), data, data + df_HEADER_SIZE + 1);
			}
		}

		const auto scheduledBefore = retransmissionSchedulers[THREAD_ID]->heap.size();
		ASSERT_TRUE(handler->DoSend(session, THREAD_ID));
		EXPECT_EQ(mockRIO.rioSendExCallCount, 1);
		EXPECT_EQ(mockRIO.lastSendLength, expected.size());
		EXPECT_EQ(memcmp(mockDelegate.dummySendBuffer, expected.data(), expected.size()), 0);
		EXPECT_EQ(mockDelegate.dummySendBuffer[expected.size()], 0x5A);
		EXPECT_EQ(retransmissionSchedulers[THREAD_ID]->heap.size(), scheduledBefore + 2);
		EXPECT_TRUE(mockDelegate.queuedSendPacketInfos.empty());
		CompleteOutstandingSend();
	}
}

// ------------------------------------------------------------
// 응답 패킷이 재전송 스케줄에는 등록되지 않고 RIO 송신만 수행하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, DoSend_UnreliablePacketPostsWithoutRetransmissionSchedule)
{
	SetupValidSendPath();
	auto* info = AllocSerializedSendPacketInfo(1);
	info->isUnreliable = true;
	mockDelegate.queuedSendPacketInfos.push_back(info);
	ASSERT_TRUE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.lastSendLength, df_HEADER_SIZE + 1);
	EXPECT_TRUE(retransmissionSchedulers[THREAD_ID]->heap.empty());
	CompleteOutstandingSend();
}

TEST_F(RUDPIOHandlerTest, DoSend_RechecksQueueWhenReservedReplacementProducesEmptyStream)
{
	SetupValidSendPath();
	auto* reserved = AllocSerializedSendPacketInfo(1);
	reserved->isUnreliable = true;
	mockDelegate.reservedSendReturn = reserved;
	bool replaced = false;
	mockDelegate.afterQueueSizeRead = [&]()
	{
		if (replaced)
		{
			return;
		}

		replaced = true;
		// Capacity one: replace the reserved packet after count=0 was captured.
		SendPacketInfo::Free(mockDelegate.reservedSendReturn);
		mockDelegate.reservedSendReturn = nullptr;
		auto* incoming = AllocSerializedSendPacketInfo(2);
		incoming->isUnreliable = true;
		mockDelegate.queuedSendPacketInfos.push_back(incoming);
		EXPECT_TRUE(handler->DoSend(session, THREAD_ID));
		EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
	};

	EXPECT_TRUE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.rioSendExCallCount, 1);
	EXPECT_TRUE(mockDelegate.queuedSendPacketInfos.empty());
	EXPECT_TRUE(retransmissionSchedulers[THREAD_ID]->heap.empty());
	if (mockRIO.lastSendRequestContext != nullptr)
	{
		CompleteOutstandingSend();
	}

	while (not mockDelegate.queuedSendPacketInfos.empty())
	{
		SendPacketInfo::Free(mockDelegate.queuedSendPacketInfos.front());
		mockDelegate.queuedSendPacketInfos.pop_front();
	}
}

TEST_F(RUDPIOHandlerTest, DoSend_SameSequenceInDifferentChannelsIsNotDeduplicated)
{
	SetupValidSendPath();
	auto* reliable = AllocSerializedSendPacketInfo(1);
	auto* unreliable = AllocSerializedSendPacketInfo(1);
	unreliable->isUnreliable = true;
	mockDelegate.queuedSendPacketInfos.push_back(reliable);
	mockDelegate.queuedSendPacketInfos.push_back(unreliable);
	ASSERT_TRUE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.lastSendLength, 2 * (df_HEADER_SIZE + 1));
	EXPECT_EQ(retransmissionSchedulers[THREAD_ID]->heap.size(), 1u);
	CompleteOutstandingSend();
}

TEST_F(RUDPIOHandlerTest, DoSend_ReplyPacketPostsWithoutRetransmissionSchedule)
{
	SetupValidSendPath();
	SendPacketInfo* info = AllocSerializedSendPacketInfo(8, true);
	ASSERT_NE(info, nullptr);
	mockDelegate.queuedSendPacketInfos.push_back(info);

	ASSERT_TRUE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.rioSendExCallCount, 1);
	{
		std::scoped_lock lock(retransmissionSchedulers[THREAD_ID]->lock);
		EXPECT_TRUE(retransmissionSchedulers[THREAD_ID]->heap.empty());
	}

	CompleteOutstandingSend();
}

// ------------------------------------------------------------
// 길이가 0인 패킷의 송신을 거부하고 세션의 송신 IO 모드를 원래 상태로 복구하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, DoSend_ZeroLengthPacketFailsAndRestoresIOMode)
{
	SetupValidSendPath();
	SendPacketInfo* info = AllocSendPacketInfo(11);
	ASSERT_NE(info, nullptr);
	mockDelegate.queuedSendPacketInfos.push_back(info);

	EXPECT_FALSE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
	EXPECT_EQ(mockDelegate.GetSendIOMode(session).load(), IO_MODE::IO_NONE_SENDING);
}

// ------------------------------------------------------------
// 주소 버퍼 등록 실패 시 송신 컨텍스트와 IO 모드가 누수 없이 롤백되는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, DoSend_AddressBufferRegistrationFailureRollsBackContextAndIOMode)
{
	SetupValidSendPath();
	mockRIO.registerRIOBufferReturn = RIO_INVALID_BUFFERID;
	SendPacketInfo* info = AllocSerializedSendPacketInfo(12);
	ASSERT_NE(info, nullptr);
	mockDelegate.queuedSendPacketInfos.push_back(info);

	EXPECT_FALSE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.registerRIOBufferCallCount, 1);
	EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
	EXPECT_EQ(mockDelegate.GetSendIOMode(session).load(), IO_MODE::IO_NONE_SENDING);
}

// ------------------------------------------------------------
// 유효하지 않은 소켓에서는 RIO 게시를 수행하지 않고 송신 IO 모드를 복구하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPIOHandlerTest, DoSend_InvalidSocketRejectsPostAndRestoresIOMode)
{
	SetupValidSendPath();
	mockDelegate.getSocketReturn = INVALID_SOCKET;
	SendPacketInfo* info = AllocSerializedSendPacketInfo(13);
	ASSERT_NE(info, nullptr);
	mockDelegate.queuedSendPacketInfos.push_back(info);

	EXPECT_FALSE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.rioSendExCallCount, 0);
	EXPECT_EQ(mockDelegate.GetSendIOMode(session).load(), IO_MODE::IO_NONE_SENDING);
}

TEST_F(RUDPIOHandlerTest, DoSend_RIOSendExFailureRestoresIOMode)
{
	SetupValidSendPath();
	mockRIO.rioSendExReturn = false;
	SendPacketInfo* info = AllocSerializedSendPacketInfo(14);
	ASSERT_NE(info, nullptr);
	mockDelegate.queuedSendPacketInfos.push_back(info);

	EXPECT_FALSE(handler->DoSend(session, THREAD_ID));
	EXPECT_EQ(mockRIO.rioSendExCallCount, 1);
	EXPECT_EQ(mockDelegate.GetSendIOMode(session).load(), IO_MODE::IO_NONE_SENDING);
}
