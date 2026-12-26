#include "PreCompile.h"
#include "RUDPSessionManager.h"
#include "Logger.h"
#include "LogExtension.h"
#include "RUDPSessionFunctionDelegate.h"

RUDPSessionManager::RUDPSessionManager(const unsigned short inMaxSessionSize, MultiSocketRUDPCore& inCore, ISessionDelegate& inSessionDelegate)
    : maxSessionSize(inMaxSessionSize)
    , core(inCore)
	, sessionDelegate(inSessionDelegate)
{
}

RUDPSessionManager::~RUDPSessionManager()
{
    ClearAllSessions();
}

bool RUDPSessionManager::Initialize(const BYTE inNumOfWorkerThreads, SessionFactoryFunc&& factory)
{
    if (isInitialized)
    {
		return true;
    }

    if (inNumOfWorkerThreads == 0)
    {
		LOG_ERROR("The number of worker threads must be greater than zero");
		return false;
    }

    if (factory == nullptr)
    {
		LOG_ERROR("Session factory function is not set");
		return false;
    }

	numOfWorkerThreads = inNumOfWorkerThreads;
	sessionFactory = std::move(factory);

    if (not CreateSessionPool())
    {
		LOG_ERROR("CreateSessionPool failed");
		return false;
    }

	isInitialized = true;
	return true;
}

RUDPSession* RUDPSessionManager::AcquireSession()
{
	if (not isInitialized)
	{
		LOG_ERROR("RUDPSessionManager is not initialized");
		return nullptr;
	}

	{
		std::scoped_lock lock(unusedSessionIdListLock);
		if (sessionAcquisitionBlocked || unusedSessionIdList.empty())
		{
			return nullptr;
		}

		const SessionIdType sessionId = unusedSessionIdList.front();
		unusedSessionIdList.pop_front();
		unusedSessionIdSet.erase(sessionId);

		RUDPSession* session = sessionList[sessionId];
		if (session == nullptr)
		{
			LOG_ERROR("Acquired session is nullptr");
		}

		return session;
	}
}

SESSION_RELEASE_RESULT RUDPSessionManager::CheckReleaseLocked(
	const SessionReleaseRequest request, OUT SESSION_STATE& outState) const
{
	const auto sessionId = request.sessionId;
	if (sessionId >= sessionList.size() || sessionList[sessionId] == nullptr)
	{
		return SESSION_RELEASE_RESULT::INVALID_SESSION_ID;
	}

	const auto& session = *sessionList[sessionId];
	if (session.GetSessionGeneration() != request.generation)
	{
		return SESSION_RELEASE_RESULT::STALE_REQUEST;
	}

	outState = session.GetSessionState();
	if (unusedSessionIdSet.contains(sessionId))
	{
		return outState == SESSION_STATE::DISCONNECTED
			? SESSION_RELEASE_RESULT::ALREADY_RELEASED
			: SESSION_RELEASE_RESULT::INVALID_SESSION_STATE;
	}

	if (outState != SESSION_STATE::RELEASING && outState != SESSION_STATE::RELEASING_BY_ABORT_RESERVED)
	{
		return SESSION_RELEASE_RESULT::INVALID_SESSION_STATE;
	}

	return SESSION_RELEASE_RESULT::SUCCESS;
}

SESSION_RELEASE_RESULT RUDPSessionManager::ResolveReleaseRequest(
	const SessionReleaseRequest request, OUT RUDPSession*& outSession)
{
	std::scoped_lock lock(unusedSessionIdListLock);
	SESSION_STATE state;
	const auto result = CheckReleaseLocked(request, state);
	outSession = result == SESSION_RELEASE_RESULT::SUCCESS ? sessionList[request.sessionId] : nullptr;
	if (result == SESSION_RELEASE_RESULT::INVALID_SESSION_ID || result == SESSION_RELEASE_RESULT::INVALID_SESSION_STATE)
	{
		sessionAcquisitionBlocked = true;
	}
	return result;
}

SESSION_RELEASE_RESULT RUDPSessionManager::FinalizeRelease(const SessionReleaseRequest request)
{
	const auto sessionId = request.sessionId;
	SESSION_STATE sessionState;
	DISCONNECT_REASON disconnectedReason;
	{
		// Read the state and reason under the same lock that protects reinitialization.
		std::scoped_lock lock(unusedSessionIdListLock);
		const auto result = CheckReleaseLocked(request, sessionState);
		if (result != SESSION_RELEASE_RESULT::SUCCESS)
		{
			// Block acquisition under the pool lock before Core publishes the post-cleanup failure.
			sessionAcquisitionBlocked = true;
			return result;
		}

		auto& session = *sessionList[sessionId];
		disconnectedReason = session.GetDisconnectedReason();
		sessionDelegate.InitializeSession(session);
		unusedSessionIdList.emplace_back(sessionId);
		unusedSessionIdSet.emplace(sessionId);
	}

	if (sessionState == SESSION_STATE::RELEASING)
	{
		DecrementConnectedCount(disconnectedReason);
	}

	return SESSION_RELEASE_RESULT::SUCCESS;
}

RUDPSession* RUDPSessionManager::GetUsingSession(const SessionIdType sessionId)
{
	if (sessionId >= sessionList.size() ||
		sessionList[sessionId] == nullptr ||
		not sessionList[sessionId]->IsUsingSession())
	{
		return nullptr;
	}

	return sessionList[sessionId];
}

const RUDPSession* RUDPSessionManager::GetUsingSession(const SessionIdType sessionId) const
{
	if (sessionId >= sessionList.size() || 
		sessionList[sessionId] == nullptr ||
		not sessionList[sessionId]->IsUsingSession())
	{
		return nullptr;
	}

	return sessionList[sessionId];
}

RUDPSession* RUDPSessionManager::GetReleasingSession(const SessionIdType sessionId) const
{
	if (sessionId >= sessionList.size() ||
		sessionList[sessionId] == nullptr ||
		not sessionList[sessionId]->IsReleasing())
	{
		return nullptr;
	}

	return sessionList[sessionId];
}

unsigned short RUDPSessionManager::GetUnusedSessionCount() const
{
	std::scoped_lock lock(unusedSessionIdListLock);
	return static_cast<unsigned short>(unusedSessionIdList.size());
}

void RUDPSessionManager::CloseAllSessions()
{
	for (auto* session : sessionList)
	{
		if (session == nullptr)
		{
			continue;
		}

		if (session->IsReserved())
		{
			sessionDelegate.AbortReservedSession(*session);
		}
	
		if (session->IsConnected())
		{
			session->DoDisconnect(DISCONNECT_REASON::NORMAL);
		}
	}

	const auto log = Logger::MakeLogObject<ServerLog>();
	log->logString = "All sessions closed";
	Logger::GetInstance().WriteLog(log);
}

void RUDPSessionManager::ClearAllSessions()
{
	{
		std::scoped_lock lock(unusedSessionIdListLock);
		unusedSessionIdList.clear();
		unusedSessionIdSet.clear();
	}

	for (auto* session : sessionList)
	{
		if (session == nullptr)
		{
			continue;
		}

		sessionDelegate.RecvContextReset(*session);
		delete session;
	}

	sessionList.clear();
	connectedUserCount.store(0);
	isInitialized = {};

	const auto log = Logger::MakeLogObject<ServerLog>();
	log->logString = "All sessions cleared";
	Logger::GetInstance().WriteLog(log);
}

void RUDPSessionManager::IncrementConnectedCount()
{
	++connectedUserCount;
	allConnectedCount.fetch_add(1, std::memory_order_relaxed);
}

void RUDPSessionManager::DecrementConnectedCount(const DISCONNECT_REASON disconnectedReason)
{
	bool isRetransmissionDisconnect = false;
	switch (disconnectedReason)
	{
	case DISCONNECT_REASON::BY_ABORT_RESERVED:
	{
		return;
	}
	case DISCONNECT_REASON::BY_RETRANSMISSION:
	{
		isRetransmissionDisconnect = true;
		break;
	}
	case DISCONNECT_REASON::NORMAL:
	case DISCONNECT_REASON::BY_ERROR:
	{
		break;
	}
	case DISCONNECT_REASON::NOT_DISCONNECTED:
	{
		LOG_ERROR(std::format("Call DecrementConnectedCount with NOT_DISCONNECTED"));
		return;
	}
	default:
	{
		LOG_ERROR(std::format("Invalid type in DecrementConnectedCount {}", static_cast<uint8_t>(disconnectedReason)));
		return;
	}
	}

	uint16_t connectedCount = connectedUserCount.load(std::memory_order_relaxed);
	while (connectedCount > 0 &&
		not connectedUserCount.compare_exchange_weak(
			connectedCount,
			static_cast<uint16_t>(connectedCount - 1),
			std::memory_order_relaxed))
	{
	}

	if (connectedCount == 0)
	{
		LOG_ERROR("Connected user count is already zero");
		return;
	}

	if (isRetransmissionDisconnect)
	{
		allDisconnectedByRetransmissionCount.fetch_add(1, std::memory_order_relaxed);
	}
	allDisconnectedCount.fetch_add(1, std::memory_order_relaxed);
}

void RUDPSessionManager::HeartbeatCheck(const unsigned long long now) const
{
	for (auto* session : sessionList)
	{
		if (session == nullptr || not session->IsUsingSession())
		{
			continue;
		}

		if (session->IsConnected() == true)
		{
			sessionDelegate.SendHeartbeatPacket(*session, now);
		}
		else if (session->IsReserved() == true)
		{
			// Abort reservations that did not connect before the configured timeout.
			if (sessionDelegate.CheckReservedSessionTimeout(*session, now) == true)
			{
				sessionDelegate.AbortReservedSession(*session);
			}
		}
	}
}

bool RUDPSessionManager::CreateSessionPool()
{
    try
	{
		std::vector<std::unique_ptr<RUDPSession>> createdSessions;
		createdSessions.reserve(maxSessionSize);
		std::vector<RUDPSession*> newSessionList;
		newSessionList.reserve(maxSessionSize);
		std::list<SessionIdType> newUnusedSessionIdList;
		std::unordered_set<SessionIdType> newUnusedSessionIdSet;
		newUnusedSessionIdSet.reserve(maxSessionSize);

		for (size_t sessionIndex = 0; sessionIndex < maxSessionSize; ++sessionIndex)
		{
			std::unique_ptr<RUDPSession> session(sessionFactory(core));
			if (session == nullptr)
			{
				LOG_ERROR(std::format("Failed to create session {}", sessionIndex));
				return false;
			}

			// A session queues release requests on its own Core, which must own this pool.
			if (not RUDPSessionFunctionDelegate::IsOwnedByCore(*session, core))
			{
				LOG_ERROR(std::format("Session {} belongs to a different Core", sessionIndex));
				return false;
			}

			sessionDelegate.SetSessionId(*session, static_cast<SessionIdType>(sessionIndex));
			sessionDelegate.SetThreadId(*session, sessionIndex % numOfWorkerThreads);
			sessionDelegate.InitializeSession(*session);
			newSessionList.emplace_back(session.get());
			newUnusedSessionIdList.emplace_back(static_cast<SessionIdType>(sessionIndex));
			newUnusedSessionIdSet.emplace(static_cast<SessionIdType>(sessionIndex));
			createdSessions.emplace_back(std::move(session));
		}

		{
			std::scoped_lock lock(unusedSessionIdListLock);
			sessionList = std::move(newSessionList);
			unusedSessionIdList = std::move(newUnusedSessionIdList);
			unusedSessionIdSet = std::move(newUnusedSessionIdSet);
			sessionAcquisitionBlocked = false;
			for (auto& session : createdSessions)
			{
				std::ignore = session.release();
			}
		}

		return true;
	}
	catch (const std::exception& e)
	{
		LOG_ERROR(std::format("Exception during session pool creation: {}", e.what()));
		return false;
	}
}
