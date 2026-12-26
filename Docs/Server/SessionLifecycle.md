# 세션 생명주기 (Session Lifecycle)

> **`RUDPSession`의 5가지 상태와 각 전이 조건, 관여 스레드, 코드 경로를 정리한다.**
> 상태 전이는 모두 CAS(Compare-And-Swap) 또는 store 기반 원자 연산으로 수행된다.

---

## 목차

1. [상태 전이 다이어그램](#1-상태-전이-다이어그램)
2. [상태 정의](#2-상태-정의)
3. [전이 1: DISCONNECTED → RESERVED](#3-전이-1-disconnected--reserved)
4. [전이 2: RESERVED → CONNECTED](#4-전이-2-reserved--connected)
5. [전이 3: RESERVED → RELEASING_BY_ABORT_RESERVED](#5-전이-3-reserved--releasing_by_abort_reserved)
6. [전이 4: CONNECTED → RELEASING](#6-전이-4-connected--releasing)
7. [전이 5: 해제 상태 → DISCONNECTED](#7-전이-5-해제-상태--disconnected)
8. [SessionStateMachine 구현](#8-sessionstatemachine-구현)
9. [콘텐츠 훅 호출 순서 보장](#9-콘텐츠-훅-호출-순서-보장)
10. [동시성 시나리오](#10-동시성-시나리오)

---

## 1. 상태 전이 다이어그램

![[SessionStateMachine.svg]]

```
           AcquireSession()
           InitReserveSession()
DISCONNECTED ──────────────────► RESERVED
    ▲                               │
    │                   ┌───────────┴──────────────┐
    │            CONNECT 패킷 수신           30초 타임아웃
    │            TryConnect() 성공          AbortReservedSession()
    │                   │                           │
    │                   ▼                           │
    │               CONNECTED                       │
    │                   │                           │
    │         DoDisconnect(reason) 호출             │
    │     (오류/재전송초과/클라이언트종료)              │
    │                   │                           │
    │                   │                           ▼
    │                   ▼             RELEASING_BY_ABORT_RESERVED
    │               RELEASING                      │
    │                   └──────────┬────────────────┘
    │                              │
    │         IO_SENDING 아님 AND
    │ outstandingRecvIo/pendingRecvLogic=0 AND
    │ activeIOCompletions=0 AND
    │ activeSendOperations=0
    │                              │
    │                  TryFinalizeDisconnect()
    │                    (Release Thread)
    └──────────────────────────────┘
         SetDisconnected() + 풀 반환
```

---

## 2. 상태 정의

```cpp
enum class SESSION_STATE : unsigned char {
    DISCONNECTED                 = 0, // 풀에 반환됨, 재사용 대기
    RESERVED                     = 1, // 세션 발급, UDP 수신 대기 중
    CONNECTED                    = 2, // 클라이언트 연결 완료, 송수신 가능
    RELEASING                    = 3, // 연결 세션 해제 진행 중
    RELEASING_BY_ABORT_RESERVED  = 4, // 연결 전 예약 세션 해제 진행 중
};
```

| 상태 | `IsUsingSession()` | 소켓 | `GetUsingSession` 접근 |
|------|-------------------|------|------------------------|
| `DISCONNECTED` | `false` | 없음 | ❌ |
| `RESERVED` | `true` | 있음 (수신 대기) | ✅ |
| `CONNECTED` | `true` | 있음 (송수신) | ✅ |
| `RELEASING` | `false` | 있음 (곧 닫힘) | ❌ |
| `RELEASING_BY_ABORT_RESERVED` | `false` | 있음 (곧 닫힘) | ❌ |

---

## 3. 전이 1: DISCONNECTED → RESERVED

**트리거:** `RUDPSessionBroker::ReserveSession()` — SessionBroker worker thread

**코드 경로:**

```cpp
// 1. ReserveSession()에서 풀의 세션을 확보한다.
RUDPSession* session = BrokerCoreAccess::AcquireSession(core);
if (!session) {
    sendBuffer.Init();
    sendBuffer << RUDP_PROTOCOL_VERSION << CONNECT_RESULT_CODE::SERVER_FULL;
    return nullptr;  // 호출자는 이 응답도 SendSessionInfoToClient()로 전송한다.
}

// 2. 브로커는 세션 상태 확인 후 BrokerCoreAccess::InitReserveSession(core, *session)을 호출한다.
auto code = InitReserveSession(*session);

// InitReserveSession 내부:
{
	// 초기화 실패도 안전하게 release queue로 전달할 수 있도록 먼저 예약 상태로 전이
	session->sessionReservedTime = GetTickCount64();
	session->stateMachine.SetReserved();
	auto releaseOnFailure = MakeScopeExit([&] { session->AbortReservedSession(); });

    // UDP 소켓 생성
    SOCKET sock = WSASocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_REGISTERED_IO);
    bind(sock, INADDR_ANY, 0);
    getsockname() → serverPort;

    // RIO 등록
    rioManager->InitializeSessionRIO(*session, session->GetThreadId());

    // 수신 대기 등록
    ioHandler->DoRecv(*session);

	releaseOnFailure.Dismiss();
}

// 3. 암호화 키 생성
InitSessionCrypto(*session);

// 4. 성공 시 응답 버퍼 구성 직후 timeout 기준 시각 재설정
sendBuffer.Init();
sendBuffer << RUDP_PROTOCOL_VERSION << CONNECT_RESULT_CODE::SUCCESS;
SetSessionInfoToBuffer(*session, rudpServerIP, sendBuffer);
sessionDelegate.SetSessionReservedTime(*session, GetTickCount64());

// 5. ReserveSession()이 반환된 뒤 호출자가 성공 또는 실패 응답을 TLS로 전송한다.
SendSessionInfoToClient(...);
```

**전이 후 상태:**
- `sessionReservedTime`은 `InitReserveSession()` 시작 시 설정되고, 성공 응답 버퍼 구성 직후 다시 설정된다. 마지막 설정 시각부터 30초 타임아웃을 계산한다.
- UDP 소켓 바인딩 완료, 클라이언트 패킷 수신 대기

---

## 4. 전이 2: RESERVED → CONNECTED

**트리거:** `CONNECT_TYPE` 패킷 수신 — RecvLogic Worker Thread

**코드 경로:**

```cpp
bool RUDPSession::TryConnect(
    NetBuffer& recvPacket,
    const sockaddr_in& inClientAddr)
{
    // ① 시퀀스 확인 (반드시 0)
    PacketSequence packetSequence;
    recvPacket >> packetSequence;
    if (packetSequence != LOGIN_PACKET_SEQUENCE) return false;  // = 0

    // ② SessionId 확인 (브로커가 발급한 ID와 일치해야 함)
    SessionIdType recvSessionId;
    recvPacket >> recvSessionId;
    if (recvSessionId != GetSessionId()) return false;

    // ③ 상태 전이 (RESERVED → CONNECTED, CAS)
    if (!stateMachine.TryTransitionToConnected()) {
        // 같은 클라이언트의 연결 ACK 유실을 복구한다.
        if (IsConnected() && CheckMyClient(inClientAddr)) {
            SendReplyToClient(packetSequence);
        }
        // 최초 전이만 true: 호출자의 연결 카운터 중복 증가를 막는다.
        return false;
    }

    // ④ 클라이언트 주소 저장
    clientAddr = inClientAddr;
    memset(&clientSockAddrInet, 0, sizeof(clientSockAddrInet));
    clientSockAddrInet.Ipv4 = inClientAddr;

    // ⑤ 수신 순서와 흐름 제어를 같은 시작 번호로 초기화
    constexpr PacketSequence startSequence = LOGIN_PACKET_SEQUENCE + 1;
    sessionPacketOrderer.Reset(startSequence);
    flowManager.Reset(startSequence);

    // ⑥ 콘텐츠 훅
    OnConnected(sessionId);   // 내부 초기화 후 콘텐츠의 OnConnected() 훅 호출

    // ⑦ ACK 전송 (sequence=0)
    SendReplyToClient(LOGIN_PACKET_SEQUENCE);

    return true;
}
```

**전이 전 검사 목록:**

| 검사 | 실패 조건 | 의미 |
|------|-----------|------|
| `packetSequence == 0` | 아닌 경우 | 잘못된 연결 요청 |
| `recvSessionId == GetSessionId()` | 불일치 | 다른 세션 ID로 연결 시도 |
| `TryTransitionToConnected()` CAS | 이미 CONNECTED/해제 상태 | 같은 클라이언트가 이미 연결됐다면 ACK만 재전송하고 `false`; 그 외에는 폐기 |

`false`가 항상 ACK 미전송을 뜻하지는 않는다. 인증된 동일 클라이언트의 중복 CONNECT는 기존 연결을 유지하며 ACK를 다시 보낸다. 이때 `OnConnected()`와 연결 카운터 갱신은 반복하지 않는다.

---

## 5. 전이 3: RESERVED → RELEASING_BY_ABORT_RESERVED

**트리거:** HeartbeatThread, 30초 경과

**코드 경로:**

```cpp
// RUDPSession::CheckReservedSessionTimeout (세션 멤버 함수)
bool CheckReservedSessionTimeout(unsigned long long now) const {
    return stateMachine.IsReserved()
        && (now - sessionReservedTime >= reservedSessionTimeoutMs);  // 기본 30000ms
}

// RUDPSession::AbortReservedSession (세션 멤버 함수)
void AbortReservedSession() {
    {
        std::scoped_lock lock(sendLifecycleMutex);
        // CAS: RESERVED → RELEASING_BY_ABORT_RESERVED (이미 CONNECTED이면 실패)
        if (!stateMachine.TryAbortReserved()) return;
        disconnectedReason = DISCONNECT_REASON::BY_ABORT_RESERVED;
    }

    // 예약 세션도 공통 Release Thread에서 close → drain → cleanup 순서를 따른다.
    SessionCoreAccess::PushToDisconnectTargetSession(core, *this);
}
```

---

## 6. 전이 4: CONNECTED → RELEASING

**트리거:** `DoDisconnect(reason)` 호출

**호출 원인:**

| 원인 | 호출 위치 |
|------|-----------|
| 콘텐츠 서버 직접 호출 | 핵 감지, 인증 실패 등 |
| 재전송 횟수 초과 | `RunRetransmissionThread` |
| 패킷 처리 실패 | `ProcessPacket` / `OnRecvPacket` 반환 false |
| 클라이언트 `DISCONNECT_TYPE` | `ProcessByPacketType` |
| RIO 오류 | `RUDPIOHandler::IOCompleted`의 `Status != 0` 처리 |

**코드 경로:**

```cpp
void RUDPSession::DoDisconnect(const DISCONNECT_REASON reason)
{
    {
        std::scoped_lock lock(sendLifecycleMutex);
        // CAS: RESERVED → RELEASING_BY_ABORT_RESERVED 또는 CONNECTED → RELEASING
        if (!stateMachine.TryTransitionToReleasing()) return;
        disconnectedReason = reason;
    }

    // 큐 mutex를 통해 종료 사유를 Release Thread에 전달한다.
    SessionCoreAccess::PushToDisconnectTargetSession(core, *this);
    // → releaseRequests에 {sessionId, generation} 등록
    // → SetEvent(sessionReleaseEventHandle)
}
```

**`TryTransitionToReleasing` CAS 두 번 시도:**

```cpp
bool SessionStateMachine::TryTransitionToReleasing()
{
    // RESERVED → RELEASING_BY_ABORT_RESERVED 시도
    SESSION_STATE expected = SESSION_STATE::RESERVED;
    if (state.compare_exchange_strong(
            expected, SESSION_STATE::RELEASING_BY_ABORT_RESERVED,
            std::memory_order_acq_rel)) {
        return true;
    }

    // CONNECTED → RELEASING 시도 (RESERVED가 아니었을 경우)
    expected = SESSION_STATE::CONNECTED;
    return state.compare_exchange_strong(
        expected, SESSION_STATE::RELEASING,
        std::memory_order_acq_rel);
}
```

---

## 7. 전이 5: 해제 상태 → DISCONNECTED

Session Release Thread가 `TryFinalizeSessionRelease(request, now)`를 호출해 해제 요청을 처리한다.

1. `ResolveReleaseRequest()`가 세션 ID와 세대, 해제 상태를 확인한다. 이전 세대의 요청과 이미 반환된 요청은 처리하지 않는다.
2. `TryFinalizeDisconnect()`가 IO 종료를 시작한다. 송수신 작업이나 수신 로직이 남아 있으면 Core가 요청을 다시 큐에 넣는다.
3. IO 종료 후 `FinalizeRIOCleanup()`이 `SessionCoreAccess::GetRIOFunctionTable(core)`로 RIO 자원을 정리한다. 남은 송신 정보는 `SessionCoreAccess::MarkSendPacketInfoErased(core, info, threadId)`로 재전송 대상에서 제외하고 해제한다.
4. 일반 연결의 경우 `OnReleased()`를 호출한다. 예약 취소 시에는 이 훅을 건너뛴다.
5. Core가 `RUDPSessionManager::FinalizeRelease(request)`를 호출한다. 매니저는 세션을 재검증하고 초기화한 뒤 풀에 반환한다. 정리 후 풀 반환에 실패하면 Core가 `SESSION_POOL_RELEASE_FAILED`를 보고한다.

**소켓 close와 `IO_SENDING` drain을 분리하는 이유:**

```
소켓 close:
  → 신규 I/O 등록 차단 및 기존 receive/send 취소 완료 유도
  → RIO buffer와 session 객체는 계속 유지

send/receive/logic drain 완료:
  → 그 뒤 RIO buffer deregister와 session pool 반환
  → completion의 session/context 접근 중 use-after-free 방지
```

**`pendingRecvLogic` 대기 이유:**

큐에 등록하기 전에 증가하고, 수신 콜백과 버퍼 정리가 끝난 뒤 감소한다.
따라서 대기 중인 작업과 실행 중인 작업을 모두 보호하며, 별도의 수신 처리 플래그는
필요하지 않다. 최종 해제에는 이 카운터뿐 아니라 송신 작업과 I/O 완료 처리의
drain 조건도 함께 만족해야 한다.

---

## 8. SessionStateMachine 구현

```cpp
class SessionStateMachine {
    std::atomic<SESSION_STATE> state{ SESSION_STATE::DISCONNECTED };

public:
    // 단순 전이 (경쟁 없음)
    void SetReserved()    { state.store(SESSION_STATE::RESERVED, memory_order_release); }
    void SetDisconnected(){ state.store(SESSION_STATE::DISCONNECTED, memory_order_release); }

    // CAS 전이 (경쟁 가능)
    bool TryTransitionToConnected() {
        SESSION_STATE expected = SESSION_STATE::RESERVED;
        return state.compare_exchange_strong(
            expected, SESSION_STATE::CONNECTED, memory_order_acq_rel);
    }

    bool TryTransitionToReleasing() {
        SESSION_STATE expected = SESSION_STATE::RESERVED;
        if (state.compare_exchange_strong(expected, SESSION_STATE::RELEASING_BY_ABORT_RESERVED, memory_order_acq_rel))
            return true;
        expected = SESSION_STATE::CONNECTED;
        return state.compare_exchange_strong(expected, SESSION_STATE::RELEASING, memory_order_acq_rel);
    }

    bool TryAbortReserved() {
        SESSION_STATE expected = SESSION_STATE::RESERVED;
        return state.compare_exchange_strong(
            expected, SESSION_STATE::RELEASING_BY_ABORT_RESERVED, memory_order_acq_rel);
    }

    // 조회
    bool IsConnected()    const { return state.load(memory_order_acquire) == SESSION_STATE::CONNECTED; }
    bool IsReserved()     const { return state.load(memory_order_acquire) == SESSION_STATE::RESERVED; }
    bool IsReleasing() const {
        auto s = state.load(memory_order_acquire);
        return s == SESSION_STATE::RELEASING
            || s == SESSION_STATE::RELEASING_BY_ABORT_RESERVED;
    }
    bool IsUsingSession() const {
        auto s = state.load(memory_order_acquire);
        return s == SESSION_STATE::RESERVED || s == SESSION_STATE::CONNECTED;
    }
};
```

---

## 9. 콘텐츠 훅 호출 순서 보장

| 훅 | 호출 시점 | 순서 보장 |
|----|-----------|-----------|
| `OnConnected()` | `TryConnect()` → ACK 전송 **전** | CONNECTED 전이 직후, 단 1회 |
| `OnDisconnected()` | `BeginIOShutdown()` → `CloseSocket()` **전** | 일반 세션의 정리를 시작할 때 단 1회 |
| `OnReleased()` | `TryFinalizeDisconnect()`에서 `FinalizeRelease()` 호출 전 | 일반 세션에서 drain과 RIO cleanup 이후 호출 |

**`OnDisconnected → OnReleased` 순서 보장:**

```
DoDisconnect():
  TryTransitionToReleasing() → SessionCoreAccess::PushToDisconnectTargetSession(core, *this)

(Session Release Thread)
  TryFinalizeDisconnect()
    BeginIOShutdown() → OnDisconnected() → CloseSocket()
    CanFinalizeIO() → 작업이 남아 있으면 false 반환 후 Core가 재시도
    FinalizeRIOCleanup() → OnReleased()
  Core → FinalizeRelease(request) → InitializeSession() → SetDisconnected()
```

일반 세션의 `OnDisconnected`와 `OnReleased`는 단일 Session Release Thread에서 위 순서로 실행되므로 두 훅 상호 간에는 별도 동기화가 필요하지 않다. `BY_ABORT_RESERVED` 경로는 아직 연결되지 않은 예약 세션이므로 두 콘텐츠 훅을 모두 생략하지만, 동일한 close/drain/cleanup 경로를 사용한다.
다만 `OnConnected`는 RecvLogic Worker에서 실행되므로, 연결 훅과 해제 훅 또는 다른 worker가 공유하는 상태에는 동기화가 필요하다.

---

## 10. 동시성 시나리오

### 시나리오 A: 동시에 두 스레드가 DoDisconnect 호출

```
[Retransmission Thread]    [RecvLogic Worker]
DoDisconnect()              DoDisconnect()
  TryTransitionToReleasing   TryTransitionToReleasing
    CONNECTED → RELEASING       이미 RELEASING → CAS 실패
    (성공)                       return (no-op)
  PushToDisconnect()
```

**결과:** OnDisconnected는 한 번만 호출됨 (CAS 원자성 보장).

### 시나리오 B: 타임아웃과 CONNECT 경쟁

```
t=29.9s: TryAbortReserved 시작 (HeartbeatThread)
t=30.0s: CONNECT 패킷 도착 (RecvLogic Worker)
  TryTransitionToConnected: RESERVED → CONNECTED (CAS 성공)
t=30.0s: TryAbortReserved: RESERVED → RELEASING_BY_ABORT_RESERVED
  CAS 실패 (이미 CONNECTED) → return
```

**결과:** 연결이 정상 수립됨. 타임아웃이 무시됨.

### 시나리오 C: CONNECT 직후 DoDisconnect

```
RecvLogic Worker:
  TryTransitionToConnected: RESERVED → CONNECTED (성공)
  OnConnected() 실행 중

다른 스레드:
  DoDisconnect()
    TryTransitionToReleasing: CONNECTED → RELEASING (성공)
    PushToDisconnectTargetSession 호출

RecvLogic Worker:
  OnConnected() 완료 후 SendReplyToClient
    TryBeginSendOperation() → false (이미 RELEASING)
    → ACK 송신 진입 거절
```

**결과:** OnConnected → OnDisconnected 순서 보장됨.  
ACK 송신은 `TryBeginSendOperation()`에서 거절된다.

---

## 관련 문서
- [[SessionComponents]] — SessionStateMachine 구현 상세
- [[RUDPSession]] — TryConnect, DoDisconnect, Disconnect 전체 코드
- [[ThreadModel]] — Session Release Thread 대기 조건
- [[Server/RUDPSessionBroker]] — RESERVED 상태 진입 (ReserveSession)
- [[MultiSocketRUDPCore]] — 해제 요청 처리와 세션 풀 반환
