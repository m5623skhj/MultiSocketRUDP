#pragma once
#include <unordered_set>

#include "RUDPSession.h"

class ISessionLifecycleAccess;
class MultiSocketRUDPCore;
// ----------------------------------------
// @brief RUDPSession 객체를 생성하는 데 사용되는 팩토리 함수의 타입 정의입니다.
// MultiSocketRUDPCore 참조를 인자로 받아 RUDPSession 포인터를 반환합니다.
// ----------------------------------------
using SessionFactoryFunc = std::function<RUDPSession* (MultiSocketRUDPCore&)>;

struct SessionReleaseRequest
{
	SessionIdType sessionId;
	uint32_t generation;
};

enum class SESSION_RELEASE_RESULT : unsigned char
{
	SUCCESS,
	INVALID_SESSION_ID,
	INVALID_SESSION_STATE,
	ALREADY_RELEASED,
	STALE_REQUEST,
};

// ----------------------------------------
// @brief RUDP 세션의 생성, 관리, 재사용을 담당하는 매니저 클래스입니다.
// 세션 풀을 통해 효율적인 세션 관리를 제공하고 연결된 세션 수를 추적합니다.
// ----------------------------------------
class RUDPSessionManager
{
	friend MultiSocketRUDPCore;
	friend class MultiSocketRUDPCoreTestAccess;

public:
	// ----------------------------------------
	// @brief RUDPSessionManager 클래스의 생성자입니다.
	// 최대 세션 수와 RUDP 코어 참조를 받아 초기화합니다.
	// @param inMaxSessionSize 관리할 최대 세션의 수입니다.
	// @param inCore RUDP 코어 인스턴스에 대한 참조입니다.
	// @param inSessionAccess 세션 초기화와 생명주기 관리에 사용하는 접근 인터페이스입니다.
	// ----------------------------------------
	explicit RUDPSessionManager(const unsigned short inMaxSessionSize, MultiSocketRUDPCore& inCore, ISessionLifecycleAccess& inSessionAccess);
	// ----------------------------------------
	// @brief RUDPSessionManager 클래스의 소멸자입니다.
	// 관리 중인 모든 세션을 정리하고 리소스를 해제합니다.
	// ----------------------------------------
	~RUDPSessionManager();
	RUDPSessionManager(const RUDPSessionManager&) = delete;
	RUDPSessionManager& operator=(const RUDPSessionManager&) = delete;
	RUDPSessionManager(RUDPSessionManager&&) = delete;
	RUDPSessionManager& operator=(RUDPSessionManager&&) = delete;

public:
	// ----------------------------------------
	// @brief RUDPSessionManager를 초기화하고 세션 풀을 생성합니다.
	// 한 번 초기화된 후에는 다시 초기화되지 않습니다.
	// @param inNumOfWorkerThreads 워커 스레드의 수입니다. 각 세션에 스레드 ID를 할당하는 데 사용됩니다.
	// @param factory 세션을 생성하는 데 사용될 팩토리 함수입니다.
	// @return 초기화 성공 시 true, 실패 시 false를 반환합니다.
	// ----------------------------------------
	bool Initialize(const BYTE inNumOfWorkerThreads, SessionFactoryFunc&& factory);

	// ----------------------------------------
	// @brief 재사용 대기 목록에서 세션 하나를 획득합니다.
	// @return 초기화 전이거나 풀이 소진 또는 차단된 경우 nullptr을 반환합니다.
	// ----------------------------------------
	[[nodiscard]]
	RUDPSession* AcquireSession();

public:
	// ----------------------------------------
	// @brief 지정된 세션 ID를 가진 사용 중인 세션을 가져옵니다.
	// 세션 ID가 유효하지 않거나 세션이 사용 중이 아닌 경우 nullptr을 반환합니다.
	// @param sessionId 검색할 세션의 고유 ID입니다.
	// @return 사용 중인 RUDPSession 포인터 또는 nullptr.
	// ----------------------------------------
	[[nodiscard]]
	RUDPSession* GetUsingSession(SessionIdType sessionId);
	// ----------------------------------------
	// @brief 지정된 세션 ID를 가진 사용 중인 세션을 const로 가져옵니다.
	// 세션 ID가 유효하지 않거나 세션이 사용 중이 아닌 경우 nullptr을 반환합니다.
	// @param sessionId 검색할 세션의 고유 ID입니다.
	// @return 사용 중인 const RUDPSession 포인터 또는 nullptr.
	// ----------------------------------------
	[[nodiscard]]
	const RUDPSession* GetUsingSession(SessionIdType sessionId) const;
	// ----------------------------------------
	// @brief 지정된 세션 ID를 가진 해제 중인 세션을 가져옵니다.
	// 세션 ID가 유효하지 않거나 세션이 해제 중이 아닌 경우 nullptr을 반환합니다.
	// @param sessionId 검색할 세션의 고유 ID입니다.
	// @return 해제 중인 RUDPSession 포인터 또는 nullptr.
	// ----------------------------------------
	[[nodiscard]]
	RUDPSession* GetReleasingSession(SessionIdType sessionId) const;

	// ----------------------------------------
	// @brief 현재 연결된 사용자의 수를 반환합니다.
	// ----------------------------------------
	[[nodiscard]]
	unsigned short GetNowSessionCount() const { return connectedUserCount.load(std::memory_order_relaxed); }
	// ----------------------------------------
	// @brief 서버 시작 후 연결 상태로 전환된 누적 세션 수를 반환합니다.
	// ----------------------------------------
	[[nodiscard]]
	unsigned int GetAllConnectedCount() const { return allConnectedCount.load(std::memory_order_relaxed); }
	// ----------------------------------------
	// @brief 예약 중단을 제외하고 연결 해제된 누적 세션 수를 반환합니다.
	// ----------------------------------------
	[[nodiscard]]
	unsigned int GetAllDisconnectedCount() const { return allDisconnectedCount.load(std::memory_order_relaxed); }
	// ----------------------------------------
	// @brief 재전송 한도 초과로 연결 해제된 누적 세션 수를 반환합니다.
	// ----------------------------------------
	[[nodiscard]]
	unsigned int GetAllDisconnectedByRetransmissionCount() const { return allDisconnectedByRetransmissionCount.load(std::memory_order_relaxed); }
	// ----------------------------------------
	// @brief 매니저가 관리할 수 있는 최대 세션 수를 반환합니다.
	// ----------------------------------------
	[[nodiscard]]
	unsigned short GetMaxSessions() const { return maxSessionSize; }
	// ----------------------------------------
	// @brief 현재 사용 가능한(재사용 대기 중인) 세션의 수를 반환합니다.
	// ----------------------------------------
	[[nodiscard]]
	unsigned short GetUnusedSessionCount() const;
	// ----------------------------------------
	// @brief RUDPSessionManager가 초기화되었는지 여부를 반환합니다.
	// ----------------------------------------
	[[nodiscard]]
	bool IsInitialized() const { return isInitialized; }

public:
	// ----------------------------------------
	// @brief 모든 활성 세션을 RELEASING 상태로 전환합니다.
	// 실제 소켓 종료, I/O drain, 풀 반환은 세션 해제 스레드가 순차적으로 수행합니다.
	// ----------------------------------------
	void CloseAllSessions();
	// ----------------------------------------
	// @brief 모든 세션 리소스를 해제하고 세션 풀을 비웁니다.
	// 관리 중인 모든 RUDPSession 객체를 삭제하고 초기화 상태를 해제합니다.
	// ----------------------------------------
	void ClearAllSessions();

public:
	// ----------------------------------------
	// @brief 현재 연결 수와 누적 연결 수를 각각 1 증가시킵니다.
	// ----------------------------------------
	void IncrementConnectedCount();
	// ----------------------------------------
	// @brief 예약 중단을 제외하고 현재 연결 수와 사유별 누적 연결 해제 수를 갱신합니다.
	// @param disconnectedReason 연결 해제 통계에 반영할 사유입니다.
	// ----------------------------------------
	void DecrementConnectedCount(const DISCONNECT_REASON disconnectedReason);

public:
	// ----------------------------------------
	// @brief 모든 활성 세션에 대해 하트비트 검사를 수행합니다.
	// 연결된 세션에는 필요한 하트비트 패킷을 보내고 제한 시간을 넘긴 예약 세션은 중단합니다.
	// ----------------------------------------
	void HeartbeatCheck(const unsigned long long now) const;

private:
	// ----------------------------------------
	// @brief 지정된 최대 세션 수만큼 세션 풀을 생성합니다.
	// 팩토리 함수를 사용하여 RUDPSession 객체를 만들고 풀에 추가합니다.
	// @return 세션 풀 생성 성공 시 true, 실패 시 false를 반환합니다.
	// ----------------------------------------
	[[nodiscard]]
	bool CreateSessionPool();

	// Core 해제 스레드에서만 요청을 확인하고 I/O 정리 후 동일 세대를 풀에 반환합니다.
	[[nodiscard]]
	SESSION_RELEASE_RESULT ResolveReleaseRequest(SessionReleaseRequest request, OUT RUDPSession*& outSession);
	[[nodiscard]]
	SESSION_RELEASE_RESULT FinalizeRelease(SessionReleaseRequest request);
	// unusedSessionIdListLock을 보유한 상태에서만 호출합니다.
	[[nodiscard]]
	SESSION_RELEASE_RESULT CheckReleaseLocked(SessionReleaseRequest request, OUT SESSION_STATE& outState) const;

private:
	BYTE numOfWorkerThreads{};

	unsigned short maxSessionSize;
	SessionFactoryFunc sessionFactory;
	std::vector<RUDPSession*> sessionList;
	// unusedSessionIdList와 함께 unusedSessionIdListLock 아래에서만 수정합니다.
	std::unordered_set<SessionIdType> unusedSessionIdSet;
	std::atomic_uint16_t connectedUserCount{};
	std::atomic_uint32_t allConnectedCount{};
	std::atomic_uint32_t allDisconnectedCount{};
	std::atomic_uint32_t allDisconnectedByRetransmissionCount{};

	std::list<SessionIdType> unusedSessionIdList;
	mutable std::recursive_mutex unusedSessionIdListLock;
	bool sessionAcquisitionBlocked{}; // unusedSessionIdListLock으로 보호합니다.

	bool isInitialized{};
	MultiSocketRUDPCore& core;
	ISessionLifecycleAccess& sessionAccess;
};
