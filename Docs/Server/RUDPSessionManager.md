# RUDPSessionManager

> **고정 크기 세션 풀 관리자.**  
> 서버 시작 시 `numOfSockets`개의 세션을 미리 생성하고,  
> 세션 객체를 재사용해 연결마다 세션 객체를 다시 할당하지 않는다. 목록·해시 집합과 세션 하위 자원에서는 런타임 할당이 발생할 수 있다.

---

## 목차

1. [설계 목적 — 풀 패턴](#1-설계-목적--풀-패턴)
2. [초기화 — `Initialize`](#2-초기화--initialize)
3. [세션 할당 — `AcquireSession`](#3-세션-할당--acquiresession)
4. [세션 반환 — `FinalizeRelease`](#4-세션-반환--finalizerelease)
5. [함수 설명](#5-함수-설명)
6. [세션 조회](#6-세션-조회)
7. [연결 수 카운터](#7-연결-수-카운터)
8. [종료 순서 — 세 단계 안전 정리](#8-종료-순서--세-단계-안전-정리)
9. [이중 반환 방지 — `unusedSessionIdSet`](#9-이중-반환-방지--unusedsessionidset)

---

## 1. 설계 목적 — 풀 패턴

**세션 객체의 할당·해제 경계:**

```
서버 시작 시:
  for i in 0..numOfSockets:
    session = factoryFunc(core)   ← 단 한 번 할당
    sessionList[i] = session      ← 인덱스 = sessionId

운영 중:
  연결: AcquireSession() → O(1) pop_front (list)
  해제: FinalizeRelease() → O(1) push_back (list)
  조회: GetUsingSession(id) → O(1) 배열 인덱스

서버 종료 시:
  delete session                  ← 단 한 번 해제
```

**성능:**

| 연산 | 시간복잡도 | 동기화 |
|------|-----------|--------|
| `AcquireSession()` | O(1) | `mutex` |
| `FinalizeRelease()` | 컨테이너 조작은 평균 O(1), 세션 초기화 비용 별도 | `mutex` |
| `GetUsingSession(id)` | O(1) | 없음 |
| `GetReleasingSession(id)` | O(1) | 없음 |

---

## 2. 초기화 — `Initialize`

```cpp
bool Initialize(const BYTE inNumOfWorkerThreads, SessionFactoryFunc&& factory);
```

이미 초기화되었으면 `true`를 반환한다. 최초 초기화에는 1개 이상의 워커와 세션 팩토리가 필요하다. `CreateSessionPool`은 다음 순서로 풀을 준비한다.

1. `sessionFactory(core)`의 결과를 임시 `unique_ptr`로 보관한다. 널 포인터이거나 `ISessionLifecycleAccess::IsOwnedByCore(*session, core)`가 거짓이면 실패한다. 다른 Core에서 만든 세션은 해제 요청을 다른 큐로 보낼 수 있기 때문이다.
2. `sessionAccess`를 통해 ID를 배열 인덱스로, 스레드 ID를 `sessionIndex % numOfWorkerThreads`로 정하고 세션을 초기화한다.
3. 모든 세션이 준비되면 `unusedSessionIdListLock` 아래에서 세션 배열, 미사용 목록과 집합을 한꺼번에 교체하고 획득 차단을 해제한다. 중간에 실패하면 임시 소유자가 생성한 세션을 정리한다.

---

## 3. 세션 할당 — `AcquireSession`

```cpp
[[nodiscard]]
RUDPSession* AcquireSession();
```

초기화 전, 획득 차단 중 또는 미사용 목록이 비어 있으면 `nullptr`를 반환한다. 그 외에는 같은 잠금 안에서 목록 맨 앞 ID를 꺼내 집합에서도 지운 뒤 `sessionList[id]`를 반환한다.

할당만으로 연결 수는 바뀌지 않는다. 브로커가 Core를 통해 예약한 뒤 최초 CONNECT가 성공해야 연결 수를 늘린다.

---

## 4. 세션 반환 — `FinalizeRelease`

```cpp
[[nodiscard]]
SESSION_RELEASE_RESULT ResolveReleaseRequest(SessionReleaseRequest request, OUT RUDPSession*& outSession);
[[nodiscard]]
SESSION_RELEASE_RESULT FinalizeRelease(SessionReleaseRequest request);
```

두 함수는 Core 해제 스레드에서 사용한다. `request`에는 세션 ID와 세대가 들어간다. `ResolveReleaseRequest`는 풀 잠금 안에서 요청을 검사하고 성공한 경우에만 `outSession`에 세션을 제공한다.

| 단계 | 결과 | Core의 처리 |
|---|---|---|
| 정리 전 검사 | `STALE_REQUEST` 또는 `ALREADY_RELEASED` | 이전 세대나 이미 반환된 세션은 건드리지 않고 요청을 끝낸다. |
| 정리 전 검사 | `INVALID_SESSION_ID` 또는 `INVALID_SESSION_STATE` | 매니저가 신규 획득을 차단하고 Core가 `SESSION_POOL_RELEASE_FAILED`를 보고한다. |
| `TryFinalizeDisconnect` | `false` | 작업이 남아 있으므로 같은 요청을 다시 큐에 넣는다. |
| 정리 후 `FinalizeRelease` | `SUCCESS` | 초기화 후 미사용 목록과 집합에 반환한다. |
| 정리 후 `FinalizeRelease` | 그 밖의 모든 결과 | 신규 획득을 차단하고 풀 반환 실패를 보고한다. 정리 전과 달리 세대 불일치도 무시하지 않는다. |

`FinalizeRelease`는 풀 잠금 아래 요청을 재검증하고 해제 상태와 사유를 저장한 뒤 `sessionAccess.InitializeSession`을 호출한다. 잠금을 해제한 뒤 일반 해제 상태에서만 연결 수를 줄인다. 예약 취소에는 연결 수 감소가 없다.

---

## 5. 함수 설명

#### `RUDPSessionManager(unsigned short inMaxSessionSize, MultiSocketRUDPCore& inCore, ISessionLifecycleAccess& inSessionAccess)`
- 최대 세션 수, 코어, 세션 접근 인터페이스를 받아 세션 풀 관리자를 구성한다.
- 세션 풀 크기와 의존성이 생성 시점에 확정되어야 하므로 필수 인자가 있는 생성자로 문서화한다.

#### `bool Initialize(BYTE inNumOfWorkerThreads, SessionFactoryFunc&& factory)`
- 세션 풀을 실제로 생성하고 각 세션에 `sessionId`와 `threadId`를 배정한다.

#### `RUDPSession* AcquireSession()`
- 재사용 가능한 세션을 하나 확보한다.

#### `ResolveReleaseRequest`와 `FinalizeRelease`
- [세션 반환](#4-세션-반환--finalizerelease)에서 정리 전후의 실패 처리를 구분한다.

#### `RUDPSession* GetUsingSession(SessionIdType sessionId)`
#### `const RUDPSession* GetUsingSession(SessionIdType sessionId) const`
- 사용 중인 세션을 조회한다.

#### `RUDPSession* GetReleasingSession(SessionIdType sessionId) const`
- `RELEASING` 또는 `RELEASING_BY_ABORT_RESERVED` 상태 세션을 조회한다.

#### `unsigned short GetNowSessionCount() const`
- 현재 연결 세션 수를 반환한다.

#### `unsigned int GetAllConnectedCount() const`
- 누적 연결 수를 반환한다.

#### `unsigned int GetAllDisconnectedCount() const`
- 누적 해제 수를 반환한다.

#### `unsigned int GetAllDisconnectedByRetransmissionCount() const`
- 재전송 한도 초과로 종료된 누적 수를 반환한다.

#### `unsigned short GetUnusedSessionCount() const`
- 재사용 가능한 세션 수를 반환한다.

#### `bool IsInitialized() const`
- 세션 매니저 초기화 여부를 반환한다.

#### `void CloseAllSessions()`
- CONNECTED 세션은 `NORMAL`, RESERVED 세션은 `BY_ABORT_RESERVED` 경로로
  각각 `RELEASING`, `RELEASING_BY_ABORT_RESERVED` 상태에 전달한다.
- 실제 소켓 close와 풀 반환은 release worker의 drain 절차가 수행한다.

### `ClearAllSessions`

```cpp
void ClearAllSessions();
```

모든 세션 리소스를 해제하고 세션 풀을 비운다. 관리 중인 모든 `RUDPSession` 객체를 삭제하고 초기화 상태를 해제한다.
#### `void IncrementConnectedCount()`
- 성공 연결 시 통계를 증가시킨다.

#### `void DecrementConnectedCount(const DISCONNECT_REASON disconnectedReason)`
- 연결 해제 시 현재/누적 통계를 갱신한다.
- 해제 사유에 따라 retransmission 종료 카운트도 함께 반영한다.

### `HeartbeatCheck`

```cpp
void HeartbeatCheck(const unsigned long long now) const;
```

모든 활성 세션에 대해 하트비트 검사를 수행한다. 연결된 세션에는 필요한 하트비트 패킷을 보내고 제한 시간을 넘긴 예약 세션은 중단한다.

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `now` | `unsigned long long` | 현재 시각 (밀리초) |

## 6. 세션 조회

| 함수 | 허용 상태 | 반환값 |
|---|---|---|
| `GetUsingSession(id)` | `RESERVED`, `CONNECTED` | 일반 오버로드는 `RUDPSession*`, const 오버로드는 `const RUDPSession*` |
| `GetReleasingSession(id)` | `RELEASING`, `RELEASING_BY_ABORT_RESERVED` | `RUDPSession*` |

ID가 범위를 벗어나거나 포인터가 없거나 상태가 맞지 않으면 `nullptr`를 반환한다. 단순 조회는 세대를 검증하지 않으므로 해제 스레드는 `ResolveReleaseRequest`를 사용한다.

---

## 7. 연결 수 카운터

```cpp
std::atomic_uint16_t connectedUserCount{ 0 };
std::atomic_uint32_t allConnectedCount{ 0 };
std::atomic_uint32_t allDisconnectedCount{ 0 };
std::atomic_uint32_t allDisconnectedByRetransmissionCount{ 0 };

void IncrementConnectedCount();
void DecrementConnectedCount(const DISCONNECT_REASON disconnectedReason);
unsigned short GetNowSessionCount() const;
unsigned int GetAllConnectedCount() const;
unsigned int GetAllDisconnectedCount() const;
unsigned int GetAllDisconnectedByRetransmissionCount() const;
```

**증가/감소 시점:**

```
IncrementConnectedCount():
  → ProcessByPacketType: CONNECT_TYPE 처리 성공 후
  → TryConnect() 반환 true 직후

DecrementConnectedCount():
  → FinalizeRelease()가 RELEASING 상태였던 세션을 풀에 반환한 뒤 호출
  → RELEASING_BY_ABORT_RESERVED는 연결된 적이 없으므로 통계에서 제외
```

**`MultiSocketRUDPCore::GetNowSessionCount()`:**

```cpp
unsigned short MultiSocketRUDPCore::GetNowSessionCount() const {
    return sessionManager->GetNowSessionCount();
}
```

---

## 8. 종료 순서 — 세 단계 안전 정리

1. **신규 연결 차단과 종료 요청** — 브로커를 중지한 뒤 `CloseAllSessions`가 예약 세션에는 `sessionAccess.AbortReservedSession(*session)`을, 연결 세션에는 `session->DoDisconnect(DISCONNECT_REASON::NORMAL)`을 호출한다.
2. **작업 완료 대기** — 모든 세션이 풀에 돌아올 때까지 IO, 수신 로직, 해제 스레드를 유지한다. [풀 반환 실패](#4-세션-반환--finalizerelease)는 강제 재사용으로 복구하지 않는다.
3. **스레드와 세션 정리** — 작업 스레드 종료 후 `ClearAllSessions`가 미사용 목록과 집합을 비우고 각 세션의 수신 컨텍스트를 `sessionAccess.RecvContextReset`으로 초기화한 뒤 세션을 삭제한다. 배열과 현재 연결 수, 초기화 상태도 초기화한다.

---

## 9. 이중 반환 방지 — `unusedSessionIdSet`

목록과 집합은 같은 mutex 아래에서 갱신한다. `AcquireSession()`은 목록 앞에서 ID를 꺼내 집합에서 지우고, `FinalizeRelease()`는 집합에 이미 있는 ID를 거부한 뒤 초기화·목록 추가·집합 추가를 수행한다. 실제 호출은 단일 release worker의 수명 계약을 따른다. 상태 검사와 객체 사용 사이까지 mutex 하나로 보호한다고 가정하지 않는다.

조회는 비소유 세션 포인터를 반환한다. 서버 종료와 재사용을 막는 별도 수명 보장이 필요하며 `IsUsingSession()` 조회만으로 포인터의 이후 수명이 고정되지 않는다.

---

## 관련 문서
- [[MultiSocketRUDPCore]] — Initialize 호출과 세션 관리자 연계
- [[SessionLifecycle]] — AcquireSession/FinalizeRelease 호출 시점
- [[RUDPSession]] — sessionId 불변식 사용
- [[ThreadModel]] — HeartbeatThread와 Session Release 흐름
