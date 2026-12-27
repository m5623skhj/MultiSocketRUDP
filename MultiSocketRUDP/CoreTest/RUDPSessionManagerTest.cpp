#include "PreCompile.h"
#include <gtest/gtest.h>

#include "MultiSocketRUDPCore.h"
#include "CoreAccess.h"
#include "../Common/etc/UtilFunc.h"
#include "RUDPSessionAccess.h"
#include "RUDPSessionManager.h"
#include "MockSessionAccess.h"
#include "RUDPSessionTestAccess.h"
#include "MultiSocketRUDPCoreTestAccess.h"
#include <array>
#include <barrier>
#include <chrono>
#include <stdexcept>

namespace
{
	template<typename T>
	concept ExposesCoreOperation =
		requires(T& core) { core.SendPacket(nullptr); } ||
		requires(T& core) { core.MarkSendPacketInfoErased(nullptr, 0); } ||
		requires(T& core) { core.GetRIOFunctionTable(); } ||
		requires(T& core, RUDPSession& session) { core.PushToDisconnectTargetSession(session); } ||
		requires(T& core) { core.EnqueueContextResult(nullptr, nullptr, 0); } ||
		requires(T& core) { core.AcquireSession(); } ||
		requires(T& core, RUDPSession& session) { core.InitReserveSession(session); };

	template<typename T>
	concept ExposesAccessOperation =
		requires(MultiSocketRUDPCore& core) { T::SendPacket(core, nullptr); } ||
		requires(MultiSocketRUDPCore& core) { T::MarkSendPacketInfoErased(core, nullptr, 0); } ||
		requires(MultiSocketRUDPCore& core) { T::GetRIOFunctionTable(core); } ||
		requires(MultiSocketRUDPCore& core, RUDPSession& session) { T::PushToDisconnectTargetSession(core, session); } ||
		requires(MultiSocketRUDPCore& core) { T::EnqueueContextResult(core, nullptr, nullptr, 0); } ||
		requires(MultiSocketRUDPCore& core) { T::AcquireSession(core); } ||
		requires(MultiSocketRUDPCore& core, RUDPSession& session) { T::InitReserveSession(core, session); };

	template<typename T>
	concept CanReleaseById = requires(T& manager, SessionIdType id) { manager.ReleaseSession(id); };
	template<typename T>
	concept CanResolveRelease = requires(T& manager, SessionReleaseRequest request, RUDPSession*& target)
	{
		manager.ResolveReleaseRequest(request, target);
	};
	template<typename T>
	concept CanFinalizeRelease = requires(T& manager, SessionReleaseRequest request) { manager.FinalizeRelease(request); };

	static_assert(!ExposesCoreOperation<MultiSocketRUDPCore>);
	static_assert(!ExposesAccessOperation<SessionCoreAccess>);
	static_assert(!ExposesAccessOperation<IOCoreAccess>);
	static_assert(!ExposesAccessOperation<BrokerCoreAccess>);
	static_assert(!CanReleaseById<RUDPSessionManager>);
	static_assert(!CanResolveRelease<RUDPSessionManager>);
	static_assert(!CanFinalizeRelease<RUDPSessionManager>);

	class ManagerTestSession final : public RUDPSession
	{
	public:
		explicit ManagerTestSession(MultiSocketRUDPCore& inCore) : RUDPSession(inCore) {}
		~ManagerTestSession() override { ++destroyedCount; }
		void OnDisconnected() override { ++disconnectedCalls; }
		void OnReleased() override
		{
			++releasedCalls;
			if (invalidateStateOnRelease)
			{
				SetStateMachineToDisconnect();
			}
		}
		bool invalidateStateOnRelease{};
		std::atomic_int disconnectedCalls{};
		std::atomic_int releasedCalls{};
		static inline std::atomic_int destroyedCount{};
	};
}

class SessionReleaseTest : public ::testing::Test
{
protected:
	using FinalizeResult = MultiSocketRUDPCoreTestAccess::FinalizeResult;

	void SetUp() override
	{
		releaseInitialized = MultiSocketRUDPCoreTestAccess::InitializeSessionRelease(core);
		ASSERT_TRUE(releaseInitialized);
		ASSERT_TRUE(MultiSocketRUDPCoreTestAccess::InitializeReleasePool(core,
			[](MultiSocketRUDPCore& owner) { return new ManagerTestSession(owner); }));
	}

	void TearDown() override
	{
		if (releaseInitialized)
		{
			MultiSocketRUDPCoreTestAccess::CleanupSessionRelease(core);
		}
	}

	MultiSocketRUDPCore core{ L"", L"" };
	bool releaseInitialized{};
};

namespace
{
	bool WaitForRelease(const auto& predicate)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (std::chrono::steady_clock::now() < deadline)
		{
			if (predicate())
			{
				return true;
			}
			Sleep(1);
		}
		return predicate();
	}
}

TEST_F(SessionReleaseTest, DisconnectRequestsStayWithTheirOwningCore)
{
	MultiSocketRUDPCore otherCore{ L"", L"" };
	ASSERT_TRUE(MultiSocketRUDPCoreTestAccess::InitializeSessionRelease(otherCore));
	auto cleanup = Util::MakeScopeExit([&] { MultiSocketRUDPCoreTestAccess::CleanupSessionRelease(otherCore); });
	ManagerTestSession first(core);
	ManagerTestSession second(otherCore);
	RUDPSessionBehaviorAccess::SetSessionId(first, 0);
	RUDPSessionBehaviorAccess::SetSessionId(second, 1);
	RUDPSessionBehaviorAccess::SetConnected(first);
	RUDPSessionBehaviorAccess::SetConnected(second);

	first.DoDisconnect(DISCONNECT_REASON::NORMAL);
	second.DoDisconnect(DISCONNECT_REASON::NORMAL);

	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::TakeReleaseSessionIds(core), std::vector<SessionIdType>{ 0 });
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::TakeReleaseSessionIds(otherCore), std::vector<SessionIdType>{ 1 });
}

TEST_F(SessionReleaseTest, WorkerProcessesNewDisconnectWhileRetryWaitsForIO)
{
	auto& manager = MultiSocketRUDPCoreTestAccess::GetSessionManager(core);
	auto* pending = static_cast<ManagerTestSession*>(manager.AcquireSession());
	auto* other = static_cast<ManagerTestSession*>(manager.AcquireSession());
	ASSERT_NE(pending, nullptr);
	ASSERT_NE(other, nullptr);
	RUDPSessionBehaviorAccess::SetConnected(*pending);
	RUDPSessionBehaviorAccess::SetConnected(*other);
	manager.IncrementConnectedCount();
	manager.IncrementConnectedCount();
	ASSERT_TRUE(MultiSocketRUDPCoreTestAccess::StartReleaseWorker(core));

	// 첫 요청의 I/O 완료를 보류한 채 같은 워커가 새 요청을 반환하는지 확인합니다.
	RUDPSessionBehaviorAccess::BeginIOCompletion(*pending);
	pending->DoDisconnect(DISCONNECT_REASON::NORMAL);
	EXPECT_TRUE(WaitForRelease([&] { return pending->disconnectedCalls == 1; }));
	other->DoDisconnect(DISCONNECT_REASON::NORMAL);
	EXPECT_TRUE(WaitForRelease([&] { return manager.GetAllDisconnectedCount() == 1; }));
	EXPECT_EQ(manager.GetUnusedSessionCount(), 1);
	EXPECT_EQ(other->releasedCalls, 1);
	EXPECT_EQ(pending->releasedCalls, 0);

	RUDPSessionBehaviorAccess::CompleteIOCompletion(*pending);
	ASSERT_TRUE(WaitForRelease([&] { return manager.GetAllDisconnectedCount() == 2; }));
	EXPECT_EQ(manager.GetUnusedSessionCount(), 2);
	EXPECT_EQ(pending->disconnectedCalls, 1);
	EXPECT_EQ(pending->releasedCalls, 1);
	EXPECT_FALSE(core.GetFatalError().has_value());
}

TEST_F(SessionReleaseTest, WorkerContinuesBatchAfterFailedPoolReturn)
{
	auto& manager = MultiSocketRUDPCoreTestAccess::GetSessionManager(core);
	auto* failed = static_cast<ManagerTestSession*>(manager.AcquireSession());
	auto* other = static_cast<ManagerTestSession*>(manager.AcquireSession());
	ASSERT_NE(failed, nullptr);
	ASSERT_NE(other, nullptr);
	RUDPSessionBehaviorAccess::SetConnected(*failed);
	RUDPSessionBehaviorAccess::SetConnected(*other);
	manager.IncrementConnectedCount();
	manager.IncrementConnectedCount();
	failed->invalidateStateOnRelease = true;
	// 두 요청을 같은 배치에 넣어 첫 오류가 뒤의 정상 반환을 건너뛰지 않는지 확인합니다.
	failed->DoDisconnect(DISCONNECT_REASON::BY_ERROR);
	other->DoDisconnect(DISCONNECT_REASON::NORMAL);
	ASSERT_TRUE(MultiSocketRUDPCoreTestAccess::StartReleaseWorker(core));

	ASSERT_TRUE(WaitForRelease([&] { return manager.GetAllDisconnectedCount() == 1; }));
	const auto error = core.GetFatalError();
	ASSERT_TRUE(error.has_value());
	EXPECT_EQ(error->code, SERVER_FATAL_ERROR_CODE::SESSION_POOL_RELEASE_FAILED);
	EXPECT_EQ(error->sessionId, failed->GetSessionId());
	EXPECT_EQ(error->releaseResult, SESSION_RELEASE_RESULT::INVALID_SESSION_STATE);
	EXPECT_EQ(failed->releasedCalls, 1);
	EXPECT_EQ(other->releasedCalls, 1);
	EXPECT_EQ(other->GetSessionState(), SESSION_STATE::DISCONNECTED);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 1);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::AcquireSession(core), nullptr);
}

TEST_F(SessionReleaseTest, InvalidQueuedIdIsFatalInsteadOfCompleted)
{
	auto& manager = MultiSocketRUDPCoreTestAccess::GetSessionManager(core);
	const SessionReleaseRequest invalid{ INVALID_SESSION_ID, 1 };
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, invalid), FinalizeResult::FATAL_ERROR);
	const auto error = core.GetFatalError();
	ASSERT_TRUE(error.has_value());
	EXPECT_EQ(error->code, SERVER_FATAL_ERROR_CODE::SESSION_POOL_RELEASE_FAILED);
	EXPECT_EQ(error->sessionId, invalid.sessionId);
	EXPECT_EQ(error->releaseResult, SESSION_RELEASE_RESULT::INVALID_SESSION_ID);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 2);
	EXPECT_EQ(manager.AcquireSession(), nullptr);
}

TEST_F(SessionReleaseTest, DisconnectedOutsidePoolOnRetryIsFatal)
{
	auto& manager = MultiSocketRUDPCoreTestAccess::GetSessionManager(core);
	auto* session = static_cast<ManagerTestSession*>(manager.AcquireSession());
	ASSERT_NE(session, nullptr);
	RUDPSessionBehaviorAccess::SetConnected(*session);
	manager.IncrementConnectedCount();
	auto& recvBuffer = RUDPSessionBehaviorAccess::GetRecvBuffer(*session);
	recvBuffer.BeginRecvLogic();
	session->DoDisconnect(DISCONNECT_REASON::NORMAL);
	const auto requests = MultiSocketRUDPCoreTestAccess::TakeReleaseRequests(core);
	ASSERT_EQ(requests.size(), 1u);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, requests.front()), FinalizeResult::RETRY);
	recvBuffer.CompleteRecvLogic();
	session->SetStateMachineToDisconnect();
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, requests.front()), FinalizeResult::FATAL_ERROR);
	const auto error = core.GetFatalError();
	ASSERT_TRUE(error.has_value());
	EXPECT_EQ(error->sessionId, session->GetSessionId());
	EXPECT_EQ(error->releaseResult, SESSION_RELEASE_RESULT::INVALID_SESSION_STATE);
	EXPECT_EQ(session->disconnectedCalls, 0);
	EXPECT_EQ(session->releasedCalls, 0);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 1);
	EXPECT_EQ(manager.AcquireSession(), nullptr);
}

TEST_F(SessionReleaseTest, FailedCommitBlocksPoolBeforeCorePublishesError)
{
	auto& manager = MultiSocketRUDPCoreTestAccess::GetSessionManager(core);
	auto* session = manager.AcquireSession();
	ASSERT_NE(session, nullptr);
	RUDPSessionBehaviorAccess::SetReleasing(*session);
	const SessionReleaseRequest request{ session->GetSessionId(), session->GetSessionGeneration() };
	RUDPSession* target = nullptr;
	ASSERT_EQ(MultiSocketRUDPCoreTestAccess::ResolveReleaseRequest(manager, request, target), SESSION_RELEASE_RESULT::SUCCESS);
	ASSERT_EQ(target, session);
	session->SetStateMachineToDisconnect();
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeRelease(manager, request), SESSION_RELEASE_RESULT::INVALID_SESSION_STATE);
	EXPECT_FALSE(core.GetFatalError().has_value());
	EXPECT_EQ(manager.GetUnusedSessionCount(), 1);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::AcquireSession(core), nullptr);
	EXPECT_EQ(manager.AcquireSession(), nullptr);
}

TEST_F(SessionReleaseTest, PoolReturnFailureReportsOnceAndBlocksNewSessions)
{
	auto& manager = MultiSocketRUDPCoreTestAccess::GetSessionManager(core);
	auto* failed = static_cast<ManagerTestSession*>(MultiSocketRUDPCoreTestAccess::AcquireSession(core));
	auto* other = static_cast<ManagerTestSession*>(MultiSocketRUDPCoreTestAccess::AcquireSession(core));
	ASSERT_NE(failed, nullptr);
	ASSERT_NE(other, nullptr);
	RUDPSessionBehaviorAccess::SetConnected(*failed);
	RUDPSessionBehaviorAccess::SetConnected(*other);
	manager.IncrementConnectedCount();
	manager.IncrementConnectedCount();
	const auto sessionId = failed->GetSessionId();
	const auto generation = failed->GetSessionGeneration();
	std::vector<ServerFatalError> errors;
	core.SetFatalErrorHandler([&errors](const ServerFatalError& error) { errors.push_back(error); });

	// Force the real manager to reject the session after I/O cleanup and OnReleased.
	failed->invalidateStateOnRelease = true;
	failed->DoDisconnect(DISCONNECT_REASON::BY_ERROR);
	other->DoDisconnect(DISCONNECT_REASON::NORMAL);
	const auto requests = MultiSocketRUDPCoreTestAccess::TakeReleaseRequests(core);
	ASSERT_EQ(requests.size(), 2u);
	ASSERT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, requests[0]), FinalizeResult::FATAL_ERROR);
	ASSERT_EQ(errors.size(), 1u);
	EXPECT_EQ(errors.front().code, SERVER_FATAL_ERROR_CODE::SESSION_POOL_RELEASE_FAILED);
	EXPECT_EQ(errors.front().sessionId, sessionId);
	EXPECT_EQ(errors.front().releaseResult, SESSION_RELEASE_RESULT::INVALID_SESSION_STATE);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);
	EXPECT_EQ(failed->GetSessionGeneration(), generation);

	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, requests[1]), FinalizeResult::COMPLETED);
	EXPECT_EQ(other->releasedCalls, 1);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 1);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::AcquireSession(core), nullptr);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 1);

	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, requests[0]), FinalizeResult::FATAL_ERROR);
	EXPECT_EQ(failed->disconnectedCalls, 1);
	EXPECT_EQ(failed->releasedCalls, 1);
	EXPECT_EQ(errors.size(), 1u);
}

TEST_F(SessionReleaseTest, PoolReturnFailureWithoutHandlerPreservesFirstFailure)
{
	auto* session = static_cast<ManagerTestSession*>(MultiSocketRUDPCoreTestAccess::AcquireSession(core));
	ASSERT_NE(session, nullptr);
	const auto sessionId = session->GetSessionId();
	RUDPSessionBehaviorAccess::SetConnected(*session);
	MultiSocketRUDPCoreTestAccess::GetSessionManager(core).IncrementConnectedCount();
	session->invalidateStateOnRelease = true;
	session->DoDisconnect(DISCONNECT_REASON::BY_ERROR);
	const auto requests = MultiSocketRUDPCoreTestAccess::TakeReleaseRequests(core);
	ASSERT_EQ(requests.size(), 1u);
	ASSERT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, requests.front()), FinalizeResult::FATAL_ERROR);

	MultiSocketRUDPCoreTestAccess::ReportFatalError(core,
		{ SERVER_FATAL_ERROR_CODE::RECV_LOGIC_WAIT_FAILED, 1, ERROR_INVALID_HANDLE });
	const auto error = core.GetFatalError();
	ASSERT_TRUE(error.has_value());
	EXPECT_EQ(error->code, SERVER_FATAL_ERROR_CODE::SESSION_POOL_RELEASE_FAILED);
	EXPECT_EQ(error->sessionId, sessionId);
	EXPECT_EQ(error->releaseResult, SESSION_RELEASE_RESULT::INVALID_SESSION_STATE);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::AcquireSession(core), nullptr);
}

class ReservedSessionReleaseTest : public SessionReleaseTest, public ::testing::WithParamInterface<DISCONNECT_REASON>
{
};

TEST_P(ReservedSessionReleaseTest, ReservationReleasePreservesConnectedUserAndSkipsCallbacks)
{
	auto& manager = MultiSocketRUDPCoreTestAccess::GetSessionManager(core);
	auto* connected = static_cast<ManagerTestSession*>(manager.AcquireSession());
	auto* reserved = static_cast<ManagerTestSession*>(manager.AcquireSession());
	ASSERT_NE(connected, nullptr);
	ASSERT_NE(reserved, nullptr);
	RUDPSessionBehaviorAccess::SetConnected(*connected);
	manager.IncrementConnectedCount();
	RUDPSessionBehaviorAccess::SetReserved(*reserved);
	const auto sessionId = reserved->GetSessionId();
	const auto generation = reserved->GetSessionGeneration();
	const auto reason = GetParam();
	if (reason == DISCONNECT_REASON::BY_ABORT_RESERVED)
	{
		RUDPSessionBehaviorAccess::AbortReservedSession(*reserved);
	}
	else
	{
		reserved->DoDisconnect(reason);
	}
	ASSERT_EQ(reserved->GetSessionState(), SESSION_STATE::RELEASING_BY_ABORT_RESERVED);
	EXPECT_EQ(reserved->GetDisconnectedReason(), reason);
	EXPECT_EQ(manager.GetReleasingSession(sessionId), reserved);
	EXPECT_EQ(manager.GetUsingSession(sessionId), nullptr);
	reserved->DoDisconnect(DISCONNECT_REASON::BY_RETRANSMISSION);
	EXPECT_EQ(reserved->GetDisconnectedReason(), reason);
	const auto original = MultiSocketRUDPCoreTestAccess::TakeReleaseRequests(core);
	ASSERT_EQ(original.size(), 1u);
	ASSERT_EQ(original.front().sessionId, sessionId);
	ASSERT_EQ(original.front().generation, generation);
	ASSERT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, original.front()), FinalizeResult::COMPLETED);
	EXPECT_EQ(reserved->disconnectedCalls, 0);
	EXPECT_EQ(reserved->releasedCalls, 0);
	EXPECT_TRUE(connected->IsConnected());
	EXPECT_EQ(manager.GetNowSessionCount(), 1);
	EXPECT_EQ(manager.GetAllConnectedCount(), 1u);
	EXPECT_EQ(manager.GetAllDisconnectedCount(), 0u);
	EXPECT_EQ(manager.GetAllDisconnectedByRetransmissionCount(), 0u);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 1);
	EXPECT_EQ(reserved->GetSessionState(), SESSION_STATE::DISCONNECTED);
	EXPECT_GT(reserved->GetSessionGeneration(), generation);
	EXPECT_EQ(manager.AcquireSession(), reserved);

	// The same object must use normal release behavior after an actual connection.
	RUDPSessionBehaviorAccess::SetConnected(*reserved);
	manager.IncrementConnectedCount();
	auto& recvBuffer = RUDPSessionBehaviorAccess::GetRecvBuffer(*reserved);
	recvBuffer.BeginRecvLogic();
	RUDPSessionBehaviorAccess::BeginIOCompletion(*reserved);
	reserved->DoDisconnect(DISCONNECT_REASON::BY_ERROR);
	ASSERT_EQ(reserved->GetSessionState(), SESSION_STATE::RELEASING);
	const auto current = MultiSocketRUDPCoreTestAccess::TakeReleaseRequests(core);
	ASSERT_EQ(current.size(), 1u);
	ASSERT_NE(current.front().generation, original.front().generation);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, current.front()), FinalizeResult::RETRY);
	EXPECT_EQ(reserved->disconnectedCalls, 0);
	EXPECT_EQ(reserved->releasedCalls, 0);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);

	recvBuffer.CompleteRecvLogic();
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, current.front()), FinalizeResult::RETRY);
	EXPECT_EQ(reserved->disconnectedCalls, 1);
	EXPECT_EQ(reserved->releasedCalls, 0);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);

	RUDPSessionBehaviorAccess::CompleteIOCompletion(*reserved);
	// A delayed retry must not finalize the new occupant, even if it is also releasing.
	MultiSocketRUDPCoreTestAccess::RequeueReleaseRequests(core, original);
	const auto stale = MultiSocketRUDPCoreTestAccess::TakeReleaseRequests(core);
	ASSERT_EQ(stale.size(), 1u);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, stale.front()), FinalizeResult::COMPLETED);
	EXPECT_EQ(reserved->releasedCalls, 0);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);
	ASSERT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, current.front()), FinalizeResult::COMPLETED);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 1);
	EXPECT_EQ(reserved->disconnectedCalls, 1);
	EXPECT_EQ(reserved->releasedCalls, 1);
	EXPECT_EQ(manager.GetNowSessionCount(), 1);
	EXPECT_EQ(manager.GetAllDisconnectedCount(), 1u);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, current.front()), FinalizeResult::COMPLETED);
	EXPECT_FALSE(core.GetFatalError().has_value());
	EXPECT_EQ(reserved->disconnectedCalls, 1);
	EXPECT_EQ(reserved->releasedCalls, 1);
	EXPECT_EQ(manager.GetNowSessionCount(), 1);
	EXPECT_EQ(manager.GetAllDisconnectedCount(), 1u);
}

INSTANTIATE_TEST_SUITE_P(ReservationReasons, ReservedSessionReleaseTest,
	::testing::Values(DISCONNECT_REASON::BY_ERROR, DISCONNECT_REASON::NORMAL,
		DISCONNECT_REASON::BY_ABORT_RESERVED));

class RUDPSessionManagerTest : public ::testing::Test
{
protected:
	MultiSocketRUDPCore core{ L"", L"" };
	RUDPSessionAccess sessionAccess;
};

TEST_F(RUDPSessionManagerTest, AcquireExhaustsPoolWithUniqueSessionIds)
{
	constexpr unsigned short maxSessions = 8;
	RUDPSessionManager manager{ maxSessions, core, sessionAccess };
	ASSERT_TRUE(manager.Initialize(3, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));

	std::set<SessionIdType> ids;
	for (unsigned short i = 0; i < maxSessions; ++i)
	{
		auto* session = manager.AcquireSession();
		ASSERT_NE(session, nullptr);
		ids.emplace(session->GetSessionId());
		EXPECT_EQ(session->GetThreadId(), i % 3);
	}
	EXPECT_EQ(ids.size(), maxSessions);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);
	EXPECT_EQ(manager.AcquireSession(), nullptr);
}

TEST_F(RUDPSessionManagerTest, ConcurrentAcquireNeverReturnsDuplicateSession)
{
	constexpr unsigned short maxSessions = 32;
	RUDPSessionManager manager{ maxSessions, core, sessionAccess };
	ASSERT_TRUE(manager.Initialize(4, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));

	std::mutex resultLock;
	std::vector<SessionIdType> ids;
	std::vector<std::jthread> threads;
	for (unsigned short i = 0; i < maxSessions; ++i)
	{
		threads.emplace_back([&]()
		{
			if (auto* session = manager.AcquireSession())
			{
				std::scoped_lock lock(resultLock);
				ids.push_back(session->GetSessionId());
			}
		});
	}
	threads.clear();

	std::set<SessionIdType> uniqueIds(ids.begin(), ids.end());
	EXPECT_EQ(ids.size(), maxSessions);
	EXPECT_EQ(uniqueIds.size(), maxSessions);
}

TEST_F(RUDPSessionManagerTest, InvalidReleaseRequestBlocksPoolWithoutRemovingFreeSlots)
{
	constexpr unsigned short maxSessions = 2;
	RUDPSessionManager manager{ maxSessions, core, sessionAccess };
	ASSERT_TRUE(manager.Initialize(1, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));

	RUDPSession* target = nullptr;
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::ResolveReleaseRequest(manager, { maxSessions, 1 }, target),
		SESSION_RELEASE_RESULT::INVALID_SESSION_ID);
	EXPECT_EQ(target, nullptr);
	EXPECT_EQ(manager.GetUnusedSessionCount(), maxSessions);
	EXPECT_EQ(manager.AcquireSession(), nullptr);
}

TEST_F(RUDPSessionManagerTest, ResolveRejectsSessionThatIsNotReleasing)
{
	constexpr unsigned short maxSessions = 1;
	RUDPSessionManager manager{ maxSessions, core, sessionAccess };
	ASSERT_TRUE(manager.Initialize(1, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));

	auto* session = manager.AcquireSession();
	ASSERT_NE(session, nullptr);

	const SessionReleaseRequest request{ session->GetSessionId(), session->GetSessionGeneration() };
	RUDPSession* target = session;
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::ResolveReleaseRequest(manager, request, target),
		SESSION_RELEASE_RESULT::INVALID_SESSION_STATE);
	EXPECT_EQ(target, nullptr);
	RUDPSessionBehaviorAccess::SetConnected(*session);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::ResolveReleaseRequest(manager, request, target),
		SESSION_RELEASE_RESULT::INVALID_SESSION_STATE);
	EXPECT_TRUE(session->IsConnected());
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);
}

// 재전송으로 인한 연결 끊김 발생 시 RUDPSessionManager의 연결 통계가 정확하게 갱신되는지 확인합니다.
// IncrementConnectedCount 호출 후 DISCONNECT_REASON::BY_RETRANSMISSION으로 DecrementConnectedCount를 호출하면,
// 현재 세션 수는 0으로, 총 연결 수는 1로, 총 연결 끊김 수는 1로, 재전송으로 인한 연결 끊김 수는 1로 기록되어야 합니다.
// 상태 변화: GetNowSessionCount는 0이 되고, GetAllConnectedCount는 1u로, GetAllDisconnectedCount는 1u로, GetAllDisconnectedByRetransmissionCount는 1u로 업데이트됩니다.
TEST_F(RUDPSessionManagerTest, DecrementConnectedCountTracksRetransmissionDisconnect)
{
	RUDPSessionManager manager{ 0, core, sessionAccess };
	manager.IncrementConnectedCount();

	manager.DecrementConnectedCount(DISCONNECT_REASON::BY_RETRANSMISSION);

	EXPECT_EQ(manager.GetNowSessionCount(), 0);
	EXPECT_EQ(manager.GetAllConnectedCount(), 1u);
	EXPECT_EQ(manager.GetAllDisconnectedCount(), 1u);
	EXPECT_EQ(manager.GetAllDisconnectedByRetransmissionCount(), 1u);
}

// DISCONNECT_REASON::BY_ABORT_RESERVED가 RUDPSessionManager의 세션 수 감소에 영향을 미치지 않는지 확인합니다.
// 이 종료 사유는 현재 세션 수에 영향을 주지 않아야 합니다.
// 상태 변화: IncrementConnectedCount 호출 후 DecrementConnectedCount(BY_ABORT_RESERVED)를 호출해도 GetNowSessionCount는 1을 유지하며,
// 연결 끊김 관련 통계는 업데이트되지 않습니다.
TEST_F(RUDPSessionManagerTest, DecrementConnectedCountIgnoresAbortReserved)
{
	RUDPSessionManager manager{ 0, core, sessionAccess };
	manager.IncrementConnectedCount();

	manager.DecrementConnectedCount(DISCONNECT_REASON::BY_ABORT_RESERVED);

	EXPECT_EQ(manager.GetNowSessionCount(), 1);
	EXPECT_EQ(manager.GetAllConnectedCount(), 1u);
	EXPECT_EQ(manager.GetAllDisconnectedCount(), 0u);
	EXPECT_EQ(manager.GetAllDisconnectedByRetransmissionCount(), 0u);
}

// ------------------------------------------------------------
// 세션 factory가 없으면 초기화가 실패하고 세션 관리자가 미초기화 상태를 유지하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPSessionManagerTest, InitializeRejectsNullFactoryAndRemainsUninitialized)
{
	RUDPSessionManager manager{ 2, core, sessionAccess };
	SessionFactoryFunc factory;

	EXPECT_FALSE(manager.Initialize(1, std::move(factory)));
	EXPECT_FALSE(manager.IsInitialized());
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);
	EXPECT_EQ(manager.AcquireSession(), nullptr);
}

// ------------------------------------------------------------
// 이미 초기화된 관리자를 다시 초기화해도 세션 풀이 중복 생성되지 않는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPSessionManagerTest, RepeatedInitializeDoesNotRecreatePool)
{
	RUDPSessionManager manager{ 3, core, sessionAccess };
	int factoryCallCount = 0;
	ASSERT_TRUE(manager.Initialize(1, [&](MultiSocketRUDPCore&)
	{
		++factoryCallCount;
		return new ManagerTestSession(core);
	}));

	EXPECT_TRUE(manager.Initialize(1, [&](MultiSocketRUDPCore&)
	{
		++factoryCallCount;
		return new ManagerTestSession(core);
	}));
	EXPECT_EQ(factoryCallCount, 3);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 3);
}

// ------------------------------------------------------------
// 해제 중인 세션이 풀로 반환된 뒤 generation과 상태를 초기화하여 재사용되는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPSessionManagerTest, ReleasingSessionReturnsToPoolAndIsReinitializedForReuse)
{
	RUDPSessionManager manager{ 1, core, sessionAccess };
	ASSERT_TRUE(manager.Initialize(1, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));
	RUDPSession* session = manager.AcquireSession();
	ASSERT_NE(session, nullptr);
	const auto sessionId = session->GetSessionId();
	const auto generation = session->GetSessionGeneration();
	RUDPSessionBehaviorAccess::SetReleasing(*session);

	ASSERT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeRelease(manager, { sessionId, generation }), SESSION_RELEASE_RESULT::SUCCESS);
	RUDPSession* target = nullptr;
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::ResolveReleaseRequest(manager, { sessionId, generation }, target),
		SESSION_RELEASE_RESULT::STALE_REQUEST);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::ResolveReleaseRequest(manager, { sessionId, session->GetSessionGeneration() }, target),
		SESSION_RELEASE_RESULT::ALREADY_RELEASED);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 1);
	EXPECT_EQ(session->GetSessionState(), SESSION_STATE::DISCONNECTED);
	EXPECT_GT(session->GetSessionGeneration(), generation);

	RUDPSession* reused = manager.AcquireSession();
	EXPECT_EQ(reused, session);
	EXPECT_EQ(reused->GetSessionId(), sessionId);
}

// ------------------------------------------------------------
// 전체 종료는 활성 세션만 release 경로로 보내며, 최종 정리가 관리자 상태를 초기화하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPSessionManagerTest, CloseAndClearVisitEverySessionAndResetManagerState)
{
	MockSessionAccess mockAccess;
	RUDPSessionManager manager{ 3, core, mockAccess };
	ManagerTestSession::destroyedCount.store(0);
	ASSERT_TRUE(manager.Initialize(1, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));
	manager.IncrementConnectedCount();

	manager.CloseAllSessions();
	EXPECT_EQ(manager.GetNowSessionCount(), 1);

	manager.ClearAllSessions();
	EXPECT_EQ(mockAccess.recvContextResetCount, 3);
	EXPECT_EQ(ManagerTestSession::destroyedCount.load(), 3);
	EXPECT_FALSE(manager.IsInitialized());
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);
}

// ------------------------------------------------------------
// 전체 종료 시 예약 세션이 일반 연결 해제가 아닌 예약 중단 경로로 전달되는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPSessionManagerTest, CloseAllSessionsRoutesReservedSessionsToAbortPath)
{
	MockSessionAccess mockAccess;
	RUDPSessionManager manager{ 1, core, mockAccess };
	ASSERT_TRUE(manager.Initialize(1, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));
	RUDPSession* reserved = manager.AcquireSession();
	ASSERT_NE(reserved, nullptr);
	RUDPSessionBehaviorAccess::SetReserved(*reserved);
	manager.IncrementConnectedCount();

	manager.CloseAllSessions();

	EXPECT_EQ(mockAccess.abortReservedCount, 1);
	EXPECT_TRUE(reserved->IsReserved());
	EXPECT_EQ(manager.GetNowSessionCount(), 1);
}

// ------------------------------------------------------------
// 상태 기반 조회 함수가 사용 중이거나 해제 중인 조건에 맞는 세션만 반환하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPSessionManagerTest, StateFilteredGettersReturnOnlyUsingSessions)
{
	RUDPSessionManager manager{ 2, core, sessionAccess };
	ASSERT_TRUE(manager.Initialize(1, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));
	RUDPSession* reserved = manager.AcquireSession();
	ASSERT_NE(reserved, nullptr);
	RUDPSessionBehaviorAccess::SetReserved(*reserved);
	ASSERT_EQ(reserved->GetSessionId(), 0);

	EXPECT_EQ(manager.GetUsingSession(0), reserved);
	EXPECT_EQ(manager.GetReleasingSession(0), nullptr);
	EXPECT_EQ(manager.GetUsingSession(2), nullptr);
	EXPECT_EQ(manager.GetReleasingSession(2), nullptr);
}

// ------------------------------------------------------------
// heartbeat 검사가 연결 세션에는 heartbeat를 보내고 만료된 예약 세션은 중단하는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPSessionManagerTest, HeartbeatCheckRoutesConnectedAndTimedOutReservedSessions)
{
	MockSessionAccess mockAccess;
	mockAccess.checkReservedTimeoutReturn = true;
	RUDPSessionManager manager{ 3, core, mockAccess };
	ASSERT_TRUE(manager.Initialize(1, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));
	RUDPSession* connected = manager.AcquireSession();
	RUDPSession* reserved = manager.AcquireSession();
	ASSERT_NE(connected, nullptr);
	ASSERT_NE(reserved, nullptr);
	RUDPSessionBehaviorAccess::SetConnected(*connected);
	RUDPSessionBehaviorAccess::SetReserved(*reserved);

	manager.HeartbeatCheck(1234);

	EXPECT_EQ(mockAccess.sendHeartbeatCount, 1);
	EXPECT_EQ(mockAccess.abortReservedCount, 1);
}

// ------------------------------------------------------------
// 제한 시간 전의 예약 세션은 heartbeat 검사에서 중단되지 않는지 확인합니다.
// ------------------------------------------------------------
TEST_F(RUDPSessionManagerTest, HeartbeatCheckDoesNotAbortReservedSessionBeforeTimeout)
{
	MockSessionAccess mockAccess;
	mockAccess.checkReservedTimeoutReturn = false;
	RUDPSessionManager manager{ 1, core, mockAccess };
	ASSERT_TRUE(manager.Initialize(1, [this](MultiSocketRUDPCore&) { return new ManagerTestSession(core); }));
	RUDPSession* reserved = manager.AcquireSession();
	ASSERT_NE(reserved, nullptr);
	RUDPSessionBehaviorAccess::SetReserved(*reserved);

	manager.HeartbeatCheck(99);

	EXPECT_EQ(mockAccess.sendHeartbeatCount, 0);
	EXPECT_EQ(mockAccess.abortReservedCount, 0);
}

TEST_F(RUDPSessionManagerTest, InitializeRejectsZeroWorkerThreadsBeforeCallingFactory)
{
	RUDPSessionManager manager{ 2, core, sessionAccess };
	int factoryCallCount = 0;

	EXPECT_FALSE(manager.Initialize(0, [&](MultiSocketRUDPCore&)
	{
		++factoryCallCount;
		return new ManagerTestSession(core);
	}));

	EXPECT_EQ(factoryCallCount, 0);
	EXPECT_FALSE(manager.IsInitialized());
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);
}

TEST_F(RUDPSessionManagerTest, NullFactoryResultRollsBackPartialPoolAndAllowsRetry)
{
	ManagerTestSession::destroyedCount.store(0);
	RUDPSessionManager manager{ 3, core, sessionAccess };
	int failedFactoryCallCount = 0;

	EXPECT_FALSE(manager.Initialize(1, [&](MultiSocketRUDPCore&) -> RUDPSession*
	{
		if (++failedFactoryCallCount == 2)
		{
			return nullptr;
		}
		return new ManagerTestSession(core);
	}));
	EXPECT_EQ(ManagerTestSession::destroyedCount.load(), 1);
	EXPECT_FALSE(manager.IsInitialized());
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);

	int retryFactoryCallCount = 0;
	EXPECT_TRUE(manager.Initialize(1, [&](MultiSocketRUDPCore&)
	{
		++retryFactoryCallCount;
		return new ManagerTestSession(core);
	}));
	EXPECT_EQ(retryFactoryCallCount, 3);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 3);
}

TEST_F(RUDPSessionManagerTest, WrongCoreRollsBackPartialPoolAndAllowsRetry)
{
	MultiSocketRUDPCore otherCore{ L"", L"" };
	RUDPSessionManager manager{ 3, core, sessionAccess };
	ManagerTestSession::destroyedCount.store(0);
	int factoryCalls = 0;

	ASSERT_FALSE(manager.Initialize(1, [&](MultiSocketRUDPCore& owner)
	{
		return new ManagerTestSession(++factoryCalls == 2 ? otherCore : owner);
	}));
	EXPECT_EQ(factoryCalls, 2);
	EXPECT_EQ(ManagerTestSession::destroyedCount.load(), 2);
	EXPECT_FALSE(manager.IsInitialized());
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);

	ASSERT_TRUE(manager.Initialize(1, [](MultiSocketRUDPCore& owner) { return new ManagerTestSession(owner); }));
	EXPECT_EQ(manager.GetUnusedSessionCount(), 3);
}

TEST_F(RUDPSessionManagerTest, ThrowingFactoryRollsBackPartialPoolAndAllowsRetry)
{
	ManagerTestSession::destroyedCount.store(0);
	RUDPSessionManager manager{ 3, core, sessionAccess };
	int failedFactoryCallCount = 0;

	EXPECT_FALSE(manager.Initialize(1, [&](MultiSocketRUDPCore&) -> RUDPSession*
	{
		if (++failedFactoryCallCount == 3)
		{
			throw std::runtime_error("factory failure");
		}
		return new ManagerTestSession(core);
	}));
	EXPECT_EQ(ManagerTestSession::destroyedCount.load(), 2);
	EXPECT_FALSE(manager.IsInitialized());
	EXPECT_EQ(manager.GetUnusedSessionCount(), 0);

	EXPECT_TRUE(manager.Initialize(1, [this](MultiSocketRUDPCore&)
	{
		return new ManagerTestSession(core);
	}));
	EXPECT_EQ(manager.GetUnusedSessionCount(), 3);
}

TEST_F(RUDPSessionManagerTest, NormalAndErrorDisconnectsUpdateStatistics)
{
	RUDPSessionManager manager{ 0, core, sessionAccess };
	manager.IncrementConnectedCount();
	manager.IncrementConnectedCount();

	manager.DecrementConnectedCount(DISCONNECT_REASON::NORMAL);
	manager.DecrementConnectedCount(DISCONNECT_REASON::BY_ERROR);

	EXPECT_EQ(manager.GetNowSessionCount(), 0);
	EXPECT_EQ(manager.GetAllConnectedCount(), 2u);
	EXPECT_EQ(manager.GetAllDisconnectedCount(), 2u);
	EXPECT_EQ(manager.GetAllDisconnectedByRetransmissionCount(), 0u);
}

TEST_F(RUDPSessionManagerTest, DisconnectCountDoesNotUnderflowWhenAlreadyZero)
{
	RUDPSessionManager manager{ 0, core, sessionAccess };

	manager.DecrementConnectedCount(DISCONNECT_REASON::NORMAL);

	EXPECT_EQ(manager.GetNowSessionCount(), 0);
	EXPECT_EQ(manager.GetAllDisconnectedCount(), 0u);
}

TEST_F(SessionReleaseTest, ConcurrentDisconnectQueuesAndReturnsSessionExactlyOnce)
{
	auto& manager = MultiSocketRUDPCoreTestAccess::GetSessionManager(core);
	RUDPSession* session = manager.AcquireSession();
	ASSERT_NE(session, nullptr);
	RUDPSessionBehaviorAccess::SetConnected(*session);
	manager.IncrementConnectedCount();

	std::barrier startBarrier{ 3 };
	auto disconnect = [&]()
	{
		startBarrier.arrive_and_wait();
		session->DoDisconnect(DISCONNECT_REASON::NORMAL);
	};
	std::array threads{ std::jthread(disconnect), std::jthread(disconnect) };
	startBarrier.arrive_and_wait();
	for (auto& thread : threads)
	{
		thread.join();
	}

	const auto requests = MultiSocketRUDPCoreTestAccess::TakeReleaseRequests(core);
	ASSERT_EQ(requests.size(), 1u);
	EXPECT_EQ(MultiSocketRUDPCoreTestAccess::FinalizeSessionRelease(core, requests.front()), FinalizeResult::COMPLETED);
	EXPECT_EQ(manager.GetUnusedSessionCount(), 2);
	EXPECT_EQ(manager.GetNowSessionCount(), 0);
	EXPECT_EQ(manager.GetAllDisconnectedCount(), 1u);
}
