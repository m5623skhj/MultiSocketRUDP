# MultiSocketRUDPCore

> **서버의 최상위 오케스트레이터.**  
> WSAStartup부터 세션 풀 구성, RIO 초기화, 스레드 시작, 세션 브로커 실행까지  
> 서버 전체 생명주기를 단일 클래스에서 관리한다.  
> 콘텐츠 개발자는 공개 API로 서버 수명주기, 연결 수 확인, TPS 측정을 수행한다. 세션 조회 함수는 내부 API다.

---

## 목차

1. [서버 시작 — `StartServer`](#1-서버-시작--startserver)
2. [서버 종료 — `StopServer`](#2-서버-종료--stopserver)
3. [함수 설명](#3-함수-설명)
4. [콘텐츠 서버 API](#4-콘텐츠-서버-api)
5. [내부 동작 — 패킷 전송 경로](#5-내부-동작--패킷-전송-경로)
6. [내부 동작 — 세션 해제 경로](#6-내부-동작--세션-해제-경로)
7. [내부 동작 — `InitReserveSession`](#7-내부-동작--initreservesession)
8. [옵션 파일 설정값 전체](#8-옵션-파일-설정값-전체)
9. [멀티소켓 구조의 의미](#9-멀티소켓-구조의-의미)
10. [의존 컴포넌트](#10-의존-컴포넌트)
11. [치명 오류 통지 API](#11-치명-오류-통지-api)
12. [NAT 환경의 고정 UDP 포트](#12-nat-환경의-고정-udp-포트)

---

## 1. 서버 시작 — `StartServer`

```cpp
bool StartServer(
    const std::wstring& coreOptionFilePath,
    const std::wstring& sessionBrokerOptionFilePath,
    SessionFactoryFunc&& factoryFunc,
    bool printLogToConsole
);
```

팩토리는 인자로 받은 Core를 세션 생성자에 그대로 전달해야 한다. `CreateSessionPool()`은 세션 ID를 할당하기 전에 `IsOwnedByCore()`로 참조 대상을 비교한다. 다른 Core에 연결된 세션이 있으면 이번에 생성한 세션을 모두 정리하고 초기화에 실패한다.

### 파라미터 상세

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `coreOptionFilePath` | `const wstring&` | 서버 코어 설정 파일 (`:SECTION { ... }` 형식) (스레드 수, 소켓 수, 재전송 등) |
| `sessionBrokerOptionFilePath` | `const wstring&` | 세션 브로커 설정 파일 (`:SESSION_BROKER { ... }` 형식) |
| `factoryFunc` | `SessionFactoryFunc&&` | `RUDPSession*` 을 반환하는 팩토리 람다. **콘텐츠 개발자가 구현** |
| `printLogToConsole` | `bool` | `true`이면 Logger가 파일과 콘솔 동시 출력 |

**`SessionFactoryFunc` 타입:**
```cpp
using SessionFactoryFunc = std::function<RUDPSession*(MultiSocketRUDPCore&)>;
```

### 반환값

| 반환값 | 의미 |
|--------|------|
| `true` | 모든 초기화 완료, 클라이언트 수락 시작 |
| `false` | 옵션 파일 읽기 실패, WSAStartup 실패, RIO 초기화 실패, SessionBroker 시작 실패 등 |

> **실패 정리:** 옵션 읽기 실패는 로거 사용 참조를 반환한다. 이후 초기화 실패 분기는 내부에서 `StopServer()`를 호출한 뒤 `false`를 반환한다. 모든 하위 예외를 `false`로 변환하는 계약은 아니다.

### 내부 실행 순서 (전체)

```
1. Logger::GetInstance().RunLoggerThread(printLogToConsole)

2. ReadOptionFile(coreOptionFilePath, sessionBrokerOptionFilePath)
   └─ g_Paser.GetValue_*() 로 INI 파싱 → 멤버 변수 설정

3. InitNetwork()
   ├─ WSAStartup(MAKEWORD(2,2))
   └─ RUDPSession::SetMaximumPacketHoldingQueueSize(maxHoldingPacketQueueSize)

4. sessionManager = make_unique<RUDPSessionManager>(numOfSockets, *this, sessionAccess)
5. sessionManager->Initialize(numOfWorkerThread, move(factoryFunc))
   └─ for i in 0..numOfSockets:
        session = sessionFactory(core)      ← 세션 매니저가 팩토리 호출
        ISessionLifecycleAccess::IsOwnedByCore(*session, core)
                                            ← 소유 Core 불일치 시 초기화 중단
        SetSessionId(session, i)
        SetThreadId(session, i % N)          ← RIO 완료 큐 분산
        sessionList.push_back(session)
        unusedSessionIdList.push_back(i)

6. InitRIO()
   ├─ rioManager = make_unique<RIOManager>(sessionAccess)
   ├─ ioHandler = make_unique<RUDPIOHandler>(*this, *rioManager, ...)
   └─ rioManager->Initialize(numOfSockets, numOfWorkerThread)
        └─ LoadRIOFunctionTable() (WSAIoctl WSAID_MULTIPLE_RIO)
        └─ for i in 0..N: RIOCreateCompletionQueue(ceil(numOfSockets/N) * (RECV_OUTSTANDING_COUNT + 1))

7. RunAllThreads()
   ├─ recvLogicThreadEventStopHandle = CreateEvent(manual, FALSE)
   ├─ sessionReleaseStopEventHandle  = CreateEvent(manual, FALSE)
   ├─ sessionReleaseEventHandle      = CreateEvent(auto,   FALSE)
   │
   ├─ Ticker::GetInstance().Start(timerTickMs)
   │
   ├─ for id in 0..N:
   │    recvIOCompletedContexts.emplace_back()
   │    recvLogicThreadEventHandles.push_back(CreateEvent(auto, FALSE))
   │    retransmissionSchedulers.emplace_back()
   │    scheduler.timerHandle = CreateWaitableTimerExW(...)
   │    scheduler.wakeEventHandle = CreateEvent(auto, FALSE)
   │
   ├─ SESSION_RELEASE_THREAD × 1 시작
   ├─ HEARTBEAT_THREAD × 1 시작
   ├─ IO_WORKER_THREAD × N 시작
   ├─ RECV_LOGIC_WORKER_THREAD × N 시작
   ├─ RETRANSMISSION_THREAD × N 시작
   │
   ├─ Sleep(1000)    ← 모든 스레드 안정화 대기
   │
   └─ sessionBroker = make_unique<RUDPSessionBroker>(*this, sessionAccess, ...)
      sessionBroker->Start(sessionBrokerPort, coreServerIp)
      └─ TCP 소켓 bind + listen + accept 스레드 시작
         TLS 워커 스레드 4개 시작
```

> `StartSessionBroker()`는 worker 생성 뒤 `Sleep(1000)`을 수행한다. 이는 고정 지연이며 worker 준비 완료를 검증하는 동기화 장벽은 아니다. 세션별 `DoRecv()` 등록은 이후 예약 과정에서 수행한다.

### 사용 예시 (전체)

```cpp
#include "MultiSocketRUDPCore.h"
#include "Player.h"
#include "Protocol.h"
#include "PlayerPacketHandlerRegister.h"

int main() {
    // 인증서 저장소 이름, 인증서 Subject Name
    MultiSocketRUDPCore core(L"MY", L"DevServerCert");

    // PacketManager에 패킷 팩토리 등록 (StartServer 이전에 반드시 호출)
    ContentsPacketRegister::Init();

    bool ok = core.StartServer(
        L"ServerOptionFile/CoreOption.txt",
        L"ServerOptionFile/SessionBrokerOption.txt",
        [](MultiSocketRUDPCore& c) -> RUDPSession* {
            return new Player(c);
        },
        true   // 콘솔 출력
    );

    if (!ok) {
        std::cerr << "서버 시작 실패\n";
        core.StopServer();
        return -1;
    }

    std::cout << "서버 시작. Enter로 종료.\n";
    std::cin.get();

    core.StopServer();
    return 0;
}
```

---

## 2. 서버 종료 — `StopServer`

```cpp
void StopServer();
```

모든 자원을 순서대로 안전하게 해제한다.

```
1. sessionBroker->Stop()
   ├─ closesocket(sessionBrokerListenSocket)   ← accept() 에러 발생 → accept 루프 종료
   ├─ sessionBrokerThread.request_stop() + join()
   └─ 워커 4개 모두 request_stop() → 큐의 미처리 소켓 닫기 → worker join
      condition_variable은 stop callback으로 깨우며 진행 중 TLS 수신은 중지 토큰을 확인

2. CloseAllSessions()
   └─ for each active session: session.DoDisconnect(NORMAL)
      → Session Release Thread가 socket만 먼저 닫음
      → IO/RecvLogic Worker가 취소 completion과 대기 작업을 drain

3. 모든 세션이 unused pool로 반환될 때까지 대기
   └─ send I/O, outstandingRecvIo, pendingRecvLogic, activeIOCompletions == 0
   └─ RIO buffer deregister 후 generation 증가

4. SetEvent(recvLogicThreadEventStopHandle)   ← Logic Worker 종료 신호
5. SetEvent(sessionReleaseStopEventHandle)    ← Release Thread 종료 신호
   SetEvent(retransmissionStopEventHandle)    ← Retransmission Worker 종료 신호

6. StopAllThreads()
   └─ 각 THREAD_GROUP별 stop_token 신호
   └─ jthread 소멸 → join() 자동 호출 (블로킹)

6. for each handle in recvLogicThreadEventHandles: CloseHandle
7. CloseHandle(recvLogicThreadEventStopHandle)
8. CloseHandle(sessionReleaseEventHandle)
9. CloseHandle(sessionReleaseStopEventHandle)

10. Ticker::GetInstance().Stop()
    └─ tickerThread.join()

11. ClearAllSession()
    ├─ unusedSessionIdList.clear()
    ├─ for each session: delete session   ← 메모리 해제
    └─ sessionList.clear()

12. Logger::GetInstance().StopLoggerThread()
    └─ SetEvent(stopHandle) → Worker 종료 → 잔여 로그 기록 후 join()

13. WSACleanup()
14. isServerStopped = true
```

> `StopServer()`는 모든 세션이 drain되어 pool로 돌아오기 전에는 worker stop event를 전달하지 않는다. 10초 경과는 강제 해제가 아니라 drain 지연 로그 기준이다.

**종료 순서가 중요한 이유:**

| 순서 위반 예시 | 발생 문제 |
|----------------|-----------|
| 스레드 종료 전 `ClearAllSession` | 스레드가 delete된 세션 포인터에 접근 → crash |
| Ticker 종료 전 Logger 종료 | Ticker의 TimerEvent가 Logger에 로그를 쓰려다 crash |
| `StopAllThreads` 전 소켓 닫기 건너뜀 | IO Worker가 영원히 RIO 완료 대기 |

---

## 3. 함수 설명

### 공개 함수

#### `MultiSocketRUDPCore(std::wstring&& inSessionBrokerCertStoreName, std::wstring&& inSessionBrokerCertSubjectName)`
- SessionBroker가 사용할 인증서 저장소 이름과 Subject Name을 보관한다.
- 인증서 정보가 없으면 브로커 초기화가 성립하지 않으므로 필수 인자가 있는 생성자로 취급한다.

#### `MultiSocketRUDPCore(TLSHelper::ServerCertificateConfig inSessionBrokerCertificateConfig)`
- SessionBroker가 사용할 서버 인증서 설정을 보관한다.
- 저장소 기반 인증서와 PFX 파일 기반 인증서를 모두 표현할 수 있는 현재 코드 기준 생성자다.

#### `bool StartServer(const std::wstring& coreOptionFilePath, const std::wstring& sessionBrokerOptionFilePath, SessionFactoryFunc&& factoryFunc, bool printLogToConsole = false)`
- 서버 전체 초기화 진입점이다.
- 옵션 파일 로드, 네트워크/RIO 초기화, 세션 풀 생성, 워커 스레드 기동, SessionBroker 시작까지 담당한다.

#### `void StopServer()`
- 서버 전체 종료 진입점이다.
- 브로커 중단, 세션 소켓 정리, 워커 스레드 정지, 세션 메모리 반환, Logger 종료, `WSACleanup()`를 순서대로 수행한다.

#### `void SetFatalErrorHandler(ServerFatalErrorHandler inHandler)`
- 공유 worker pipeline을 계속 신뢰할 수 없는 치명 오류를 상위 레이어에 전달할 callback을 등록한다.
- callback은 오류 발생 worker thread에서 호출되므로 제어 스레드에 재시작 요청을 전달하는 짧은 작업만 수행해야 한다.

#### `std::optional<ServerFatalError> GetFatalError() const`
- 코어 instance 수명 동안 저장된 최초 치명 오류를 반환한다.
- 오류가 없으면 `std::nullopt`를 반환한다.

#### `bool IsServerStopped() const`
- 서버가 완전히 종료되었는지 반환한다.

#### `unsigned short GetNowSessionCount() const`
- 현재 CONNECTED 상태 세션 수를 반환한다.

#### `unsigned short GetUnusedSessionCount() const`
- 현재 세션 풀에 남아 있는 미사용 세션 수를 반환한다.

#### `unsigned int GetAllConnectedCount() const`
- 서버 시작 이후 누적 연결 성공 횟수를 반환한다.

#### `unsigned int GetAllDisconnectedCount() const`
- 서버 시작 이후 누적 연결 해제 횟수를 반환한다.

#### `unsigned int GetAllDisconnectedByRetransmissionCount() const`
- 재전송 한도 초과로 종료된 누적 세션 수를 반환한다.

### `GetPayloadLength`

```cpp
[[nodiscard]]
static WORD GetPayloadLength(OUT const NetBuffer& buffer);
```

`NetBuffer`에서 페이로드 길이를 추출한다. 패킷 형식 검증이나 디버깅 시 유용한 정적 유틸이다.

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `buffer` | `const NetBuffer&` | **[출력]** 페이로드 길이를 포함하는 `NetBuffer` 객체 |

**반환값**: 페이로드 길이 (`WORD` 형식).

> 반환값을 무시하면 컴파일 경고가 발생한다. 호출 측에서 반드시 검사해야 한다.
#### `int32_t GetTPS() const`
- 현재 TPS 카운터 값을 반환한다.

#### `void ResetTPS() const`
- TPS 카운터를 0으로 초기화한다.

#### 전송 타이밍 조회

```cpp
unsigned int GetHeartbeatThreadSleepMs() const;
unsigned int GetInitialRetransmissionMs() const;
unsigned int GetMinRetransmissionMs() const;
unsigned int GetMaxRetransmissionMs() const;
unsigned int GetUnreliableQueueCapacity() const;
```

- heartbeat 주기, 초기/최소/최대 재전송 timeout(RTO), 세션별 비신뢰성 송신 큐 용량을 반환한다.

### 비공개 함수

#### `SendPacket`

```cpp
[[nodiscard]]
virtual bool SendPacket(SendPacketInfo* sendPacketInfo) const;
```

세션에서 `SessionCoreAccess`를 통해 호출한다. 송신 큐에 별도 참조를 등록하고 IO 핸들러에 송신을 요청한다. 반환값은 상대방의 수신 확인을 의미하지 않는다.

반환값을 무시하면 컴파일 경고가 발생한다. 호출 측에서 반드시 검사해야 한다.
#### `MarkSendPacketInfoErased`

```cpp
void MarkSendPacketInfoErased(OUT SendPacketInfo* eraseTarget, ThreadIdType threadId);
```

지정 스레드의 재전송 스케줄러 잠금 아래 패킷을 재전송 대상에서 제외한다.

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `eraseTarget` | `SendPacketInfo*` | **[출력]** 재전송에서 제외할 패킷 정보 |
| `threadId` | `ThreadIdType` | 재전송 스케줄러가 속한 스레드 ID |

- ACK 수신 후 특정 `SendPacketInfo`를 erased 상태로 표시한다.
- 대상 `threadId`의 `RetransmissionScheduler`가 존재하면 scheduler lock 안에서 `isErasedPacketInfo`를 설정한다.
- heap에 이미 들어간 entry는 즉시 제거하지 않고, 재전송 스레드가 pop할 때 stale entry로 폐기한다.
#### `GetRIOFunctionTable`

```cpp
[[nodiscard]]
RIO_EXTENSION_FUNCTION_TABLE GetRIOFunctionTable() const;
```

세션이 RIO 자원을 정리할 때 `SessionCoreAccess`를 통해 조회한다.

**반환값**
RIO 확장 함수 테이블을 반환한다. 반환값을 무시하면 컴파일 경고가 발생한다. 호출 측에서 반드시 검사해야 한다.
#### `PushToDisconnectTargetSession`

```cpp
void PushToDisconnectTargetSession(RUDPSession& session);
```

RELEASE 대상 세션을 release queue에 넣고 Session Release Thread를 깨운다.
#### `RUDPSession* AcquireSession() const`
- 세션 매니저에서 재사용 가능한 세션을 하나 확보한다.
- SessionBroker가 새 연결을 발급할 때 간접 호출된다.

#### `RUDPSession* GetUsingSession(SessionIdType sessionId) const`
- RESERVED 또는 CONNECTED 상태 세션을 조회한다.
- 반환 직후 상태가 바뀔 수 있으므로 즉시 검증 후 사용해야 한다.

#### `CONNECT_RESULT_CODE InitReserveSession(OUT RUDPSession& session) const`
- 세션 소켓 생성, 세션 RIO 초기화, 첫 `DoRecv()` 등록, RESERVED 상태 전이를 수행한다.
- SessionBroker가 새 세션을 발급할 때 호출된다.

---

## 4. 콘텐츠 서버 API

### 서버 상태 조회

```cpp
// 서버 종료 완료 여부
bool IsServerStopped() const;
// → isServerStopped atomic 값 반환

// 현재 연결된 세션 수 (CONNECTED 상태)
unsigned short GetNowSessionCount() const;
// → sessionManager->GetNowSessionCount() → connectedUserCount.load()

// 현재 미사용 세션 수
unsigned short GetUnusedSessionCount() const;
// → sessionManager->GetUnusedSessionCount()

// 서버 시작 이후 누적 연결 수
unsigned int GetAllConnectedCount() const;

// 서버 시작 이후 누적 연결 해제 수
unsigned int GetAllDisconnectedCount() const;

// 재전송 한도 초과로 종료된 누적 세션 수
unsigned int GetAllDisconnectedByRetransmissionCount() const;
```

### TPS (초당 처리 패킷 수) 모니터링

```cpp
int32_t GetTPS() const;
// → packetProcessor->GetTPS()
// → SEND_TYPE 패킷 성공 처리 시마다 atomic++ 됨

void ResetTPS() const;
// → tps.store(0, relaxed)
// → 주기적으로 읽고 초기화하는 패턴으로 사용
```

**사용 예시 (모니터링 스레드):**

```cpp
// 서버 모니터링 예시
std::thread monitorThread([&]() {
    while (!core.IsServerStopped()) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        int32_t tps = core.GetTPS();
        core.ResetTPS();
        int sessions = core.GetNowSessionCount();
        LOG_DEBUG(std::format("TPS: {}, Sessions: {}", tps, sessions));
    }
});
```

### 세션 접근

콘텐츠 코드는 보유한 세션 참조로 `SendPacket()` 또는 `DoDisconnect(reason)`을 호출한다. Core의 송신 큐, RIO 함수 테이블, 세션 풀은 내부에서 관리한다.

---

## 5. 내부 동작 — 패킷 전송 경로

`session->SendPacket(packet)` 호출 이후의 전체 경로:

```
[콘텐츠 레이어] RUDPSession::SendPacket(IPacket&)
    ↓ 시퀀스 증가, 직렬화
[흐름 제어] CanSend() → PendingQueue 또는 →
    ↓
[내부] RUDPSession::SendPacketImmediate()
    ↓ AES-GCM EncodePacket
    ↓ SessionCoreAccess::SendPacket(core, sendPacketInfo)
[코어] MultiSocketRUDPCore::SendPacket(SendPacketInfo*)
    ↓ refCount++, SendContext 큐에 삽입
[IO 핸들러] RUDPIOHandler::DoSend(session, threadId)
    ↓ IO_SENDING CAS 획득
[스트림] RUDPIOHandler::MakeSendStream(session, threadId)
    ↓ 32KB 할당 버퍼에 최대 1024바이트의 완전한 프레임만 배치
[RIO] rioManager.RIOSendEx(rioRQ, context, ...)
    ↓ 완료 큐에 등록
[IO Worker] RIODequeueCompletion → IOCompleted → SendIOCompleted
    ↓ IO_NONE_SENDING 복원
[재시도] DoSend() 재호출 → 큐에 남은 패킷 처리
```

---

## 6. 내부 동작 — 세션 해제 경로

```
[세션] DoDisconnect(reason) 또는 AbortReservedSession()
    ↓ 해제 상태로 전이 후 종료 사유 기록
    ↓ SessionCoreAccess::PushToDisconnectTargetSession(core, *this)
    ↓ releaseRequestsLock 아래 {sessionId, generation} 등록 및 이벤트 신호

[Session Release Thread] TryFinalizeSessionRelease(request, now)
    ↓ ResolveReleaseRequest()로 세션 ID, 세대 및 상태 확인
    ↓ TryFinalizeDisconnect()에서 소켓 종료 및 미완료 IO 확인
    ├─ 처리 중인 작업이 남으면 해제 요청 재시도
    └─ 정리 가능하면 RIO 자원과 송신 정보 정리
         ↓ 일반 연결은 OnReleased() 호출
         ↓ RUDPSessionManager::FinalizeRelease(request)
         ↓ 세션 재초기화 및 풀 반환, 일반 연결의 카운터 갱신
```

---

## 7. 내부 동작 — `InitReserveSession`

`RUDPSessionBroker`는 `BrokerCoreAccess::AcquireSession(core)`로 세션을 확보하고, 상태를 확인한 뒤 `BrokerCoreAccess::InitReserveSession(core, session)`을 호출한다.

```cpp
[[nodiscard]]
CONNECT_RESULT_CODE MultiSocketRUDPCore::InitReserveSession(OUT RUDPSession& session) const
```

```
1. session을 RESERVED로 표시하고 실패 시 release할 scope guard 설정

2. CreateRUDPSocket()
   ├─ WSASocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP, WSA_FLAG_REGISTERED_IO)
   ├─ bind(INADDR_ANY, port)       ← 기본 0, 고정 범위면 시작 포트+세션 ID
   └─ getsockname() → session.socketContext.SetServerPort(ntohs(addr.sin_port))

   실패 → CREATE_SOCKET_FAILED 반환

   실패 → scope guard가 AbortReservedSession()으로 공통 drain 경로에 전달

3. rioManager->InitializeSessionRIO(session, session.GetThreadId())
   ├─ recvCQ = rioCompletionQueues[threadId]
   ├─ sendCQ = rioCompletionQueues[threadId]   (동일 큐 사용)
   └─ sessionAccess.InitializeSessionRIO(session, rioFunctionTable, recvCQ, sendCQ)
        └─ session.InitializeRIO(...)
             ├─ SessionRecvContext::Initialize()
             │    └─ 8개 RecvBufferSlot 각각에 data/local/remote buffer 등록
             ├─ SessionSendContext::Initialize()
             │    └─ RIORegisterBuffer(rioSendBuffer, 32KB)
             └─ RIOCreateRequestQueue(sock, 8, 1, 1, 1, recvCQ, sendCQ, &cachedSessionId)

   실패 → RIO_INIT_FAILED 반환

4. ioHandler->DoRecv(session)
   └─ free receive context를 모두 RIOReceiveEx에 등록
   실패 → DO_RECV_FAILED 반환

5. releaseOnFailure.Dismiss()    ← 성공, release 가드 해제
   return SUCCESS
```

**`RIOCreateRequestQueue` 파라미터:**

```cpp
RIOCreateRequestQueue(
    sock,          // 세션 소켓
    RECV_OUTSTANDING_COUNT, // MaxOutstandingReceive (현재 8)
    1,             // MaxReceiveDataBuffers
    1,             // MaxOutstandingSend
    1,             // MaxSendDataBuffers
    recvCQ,        // 수신 완료 큐
    sendCQ,        // 송신 완료 큐
    &cachedSessionId // SocketContext (완료 시 RIORESULT.SocketContext로 반환)
);
```

> **MaxOutstandingReceive = `RECV_OUTSTANDING_COUNT` (현재 8):**
> `DoRecv()`는 사용 가능한 수신 context를 모두 등록해, 처리 중인 데이터그램이 있어도 다음 수신을 이어간다.

---

## 8. 옵션 파일 설정값 전체

### `ServerOptionFile/CoreOption.txt`

```ini
:CORE
{
    UNRELIABLE_QUEUE_CAPACITY = 64
    THREAD_COUNT = 4
    NUM_OF_SOCKET = 1100
    MAX_PACKET_RETRANSMISSION_COUNT = 16
    WORKER_THREAD_ONE_FRAME_MS = 16
    RETRANSMISSION_MS = 50
    MIN_RETRANSMISSION_MS = 16
    MAX_RETRANSMISSION_MS = 100
    HEARTBEAT_THREAD_SLEEP_MS = 5000
    TIMER_TICK_MS = 100
    MAX_HOLDING_PACKET_QUEUE_SIZE = 32
    SIMULATED_PACKET_LOSS_PERCENT = 0
    SIMULATED_PACKET_LOSS_SEED = 12345
}

:SERIALIZEBUF
{
    PACKET_CODE = 119
    PACKET_KEY = 50
}
```

### `ServerOptionFile/SessionBrokerOption.txt`

```ini
:SESSION_BROKER
{
    CORE_IP = "127.0.0.1"
    SESSION_BROKER_PORT = 11011
}
```

위 값은 현재 샘플 옵션 파일의 기본값이다. 배포 환경에서는 `CORE_IP`와 포트를 실제 접근 가능한 주소로 변경한다.

### 설정값 선택 가이드

재전송 범위는 `0 < MIN_RETRANSMISSION_MS <= RETRANSMISSION_MS <= MAX_RETRANSMISSION_MS`를 만족해야 한다. 최소값과 최대값 중 하나만 제공하거나 범위를 어기면 옵션 로딩이 실패한다. `SIMULATED_PACKET_LOSS_PERCENT`는 코드에서 상한을 검사하지 않으므로 반드시 `[0, 100]` 범위로 설정한다.

`UNRELIABLE_QUEUE_CAPACITY`는 세션별 최신성 우선 송신 큐의 최대 미송신 항목 수이며 기본값은 `64`, 허용 범위는 `1..65535`다. 큐가 가득 차면 가장 오래된 미송신 항목이 새 항목으로 교체된다.

> **`WORKER_THREAD_ONE_FRAME_MS` 제한:** 현재 `BuildConfig.h`의 `USE_IO_WORKER_THREAD_SLEEP_FOR_FRAME`은 `USE_WORKER_THREAD_SLEEP_ZERO`가 기본이라 IO Worker가 항상 `Sleep(0)`을 호출한다. 벤치마크 빌드는 `RUDP_RTT_BENCHMARK_BUILD`로 sleep을 비활성화한다. 두 모드에서는 옵션 파일의 `WORKER_THREAD_ONE_FRAME_MS` 값이 실행 동작에 반영되지 않는다. `USE_WORKER_THREAD_SLEEP_FOR_FRAME`로 다시 빌드한 경우에만 이 값으로 frame 잔여 시간을 sleep한다.

| 시나리오 | 권장 설정 |
|----------|-----------|
| IO Worker sleep 조정 | 현재 빌드에서는 `WORKER_THREAD_ONE_FRAME_MS`가 무효다. compile-time sleep mode 변경 후에만 조정 |
| 세션 수 많음 (1000+) | `THREAD_COUNT` ≥ 4, `NUM_OF_SOCKET` 적절히 |
| 불안정 네트워크 | `MAX_PACKET_RETRANSMISSION_COUNT` 증가, `RETRANSMISSION_MS`와 `MAX_RETRANSMISSION_MS`를 함께 조정 |
| 고빈도 하트비트 필요 | `HEARTBEAT_THREAD_SLEEP_MS` 감소 |
| 최신 상태 갱신 burst 흡수 | 메모리와 지연 상한을 고려해 `UNRELIABLE_QUEUE_CAPACITY` 조정 |

---

## 9. 멀티소켓 구조의 의미

기존 IOCP 서버가 **하나의 서버 소켓**에서 모든 클라이언트 패킷을 처리하는 것과 달리,  
MultiSocketRUDP는 **세션마다 독립된 UDP 소켓을 가진다.**

```
전통적 UDP 서버:
  하나의 소켓 → recvfrom → 클라이언트 주소로 분기

MultiSocketRUDP:
  세션 A → 자체 UDP 소켓 (Port 50001) → RIO 완료 큐 [0]
  세션 B → 자체 UDP 소켓 (Port 50002) → RIO 완료 큐 [0]
  세션 C → 자체 UDP 소켓 (Port 50003) → RIO 완료 큐 [1]
  세션 D → 자체 UDP 소켓 (Port 50004) → RIO 완료 큐 [1]
```

**장점:**
- **RIO 완료 큐 분리**: 세션이 스레드에 고정 배정되어 완료 큐 경쟁 없음
- **주소 검증 간소화**: 소켓마다 알려진 클라이언트만 수신하므로 IP+Port 검증 용이
- **암호화 컨텍스트 분리**: 세션 키가 소켓 단위로 독립 → 키 공유 위험 없음

**단점:**
- OS 소켓 자원 소비 증가 (파일 디스크립터 1개/세션)
- 포트 자원 소비 (OS가 임시 포트 할당)

> **실제 포트 범위**: 기본은 `bind(port=0)`, 고정 범위를 설정하면 해당 범위를 사용한다.
> Windows: `netsh int ipv4 show dynamicport udp`으로 확인 가능.

---

## 10. 의존 컴포넌트

```
MultiSocketRUDPCore
 ├── unique_ptr<RUDPSessionManager>       ← 세션 풀
 ├── unique_ptr<RIOManager>               ← RIO 완료 큐 / 버퍼 등록
 ├── unique_ptr<RUDPIOHandler>            ← DoRecv / DoSend / IOCompleted
 ├── unique_ptr<RUDPPacketProcessor>      ← PacketType 분기, DecodePacket
 ├── unique_ptr<RUDPSessionBroker>        ← TLS 세션 발급
 ├── unique_ptr<RUDPThreadManager>        ← jthread 그룹 관리
 │
 ├── RUDPSessionAccess                  ← 역할별 세션 접근 인터페이스 구현체
 │    └─ RUDPSession private 멤버에 접근하는 브릿지
 │
 ├── CTLSMemoryPool<IOContext>            ← Send IOContext TLS 풀
 ├── CTLSMemoryPool<RecvIOCompletedContext> ← Recv 완료 컨텍스트 TLS 풀
 │
 ├── vector<CListBaseQueue<RecvIOCompletedContext*>> recvIOCompletedContexts[N]
 ├── vector<HANDLE> recvLogicThreadEventHandles[N]  ← AutoResetEvent
 ├── vector<unique_ptr<RetransmissionScheduler>> retransmissionSchedulers[N]
 │    ├── priority_queue<RetransmissionHeapEntry> heap
 │    ├── HANDLE timerHandle
 │    └── HANDLE wakeEventHandle
 └── list<SessionReleaseRequest> releaseRequests
```

### 역할별 세션 접근 권한

Core는 [RUDPSessionAccess](../../MultiSocketRUDP/MultiSocketRUDPServer/RUDPSessionAccess.h) 한 개를 소유한다. 각 구성 요소는 생성 시 필요한 인터페이스의 참조만 받아 `sessionAccess`에 보관한다. 인터페이스의 비공개 함수는 해당 호출자만 사용할 수 있다.

| 호출자 | 인터페이스 | 허용 범위 |
|---|---|---|
| `RIOManager` | `ISessionRIOInitAccess` | 세션 RIO 초기화 |
| `RUDPSessionManager` | `ISessionLifecycleAccess` | 소유 Core 검사, 풀 초기화, 하트비트와 예약 만료 |
| `RUDPPacketProcessor` | `ISessionPacketProcessingAccess` | 연결과 패킷 처리, 복호화 정보 조회 |
| `RUDPIOHandler` | `ISessionSendRecvAccess` | 송수신 큐와 버퍼, 소켓, IO 완료 카운터 |
| `RUDPSessionBroker` | `ISessionReservationAccess` | 예약 취소, 암호화 정보 설정, 응답 정보 조회 |

소유권 검사와 IO 완료 카운터 갱신은 정적 함수로 실제 세션에 적용한다. `IOCompleted()`는 완료 처리를 시작한 뒤 범위 종료 시 카운터를 복원한다. 이전 세대의 IO나 실패 응답으로 일찍 반환해도 같은 정리 경로를 따른다.

### 역할별 Core 접근 권한

[CoreAccess.h](../../MultiSocketRUDP/MultiSocketRUDPServer/CoreAccess.h)의 각 클래스는 한 역할에만 `friend` 권한을 준다. 호출자는 자신이 보유한 Core 참조를 `private static` 함수의 첫 인자로 전달한다. 세 클래스는 Core 포인터를 저장하지 않는다.

| 호출자 | 접근 클래스 | 허용 함수 |
|---|---|---|
| `RUDPSession` | `SessionCoreAccess` | `SendPacket`, `MarkSendPacketInfoErased`, `GetRIOFunctionTable`, `PushToDisconnectTargetSession` |
| `RUDPIOHandler` | `IOCoreAccess` | `EnqueueContextResult` |
| `RUDPSessionBroker` | `BrokerCoreAccess` | `AcquireSession`, `InitReserveSession` |

x64 CoreTest 빌드에서는 [CoreAccessRoles.check.cpp](../../MultiSocketRUDP/CoreTest/CoreAccessRoles.check.cpp)를 구문 검사 전용으로 컴파일한다. 각 역할에서 자신의 접근 클래스 호출은 허용되고, 다른 두 접근 클래스와 Core의 비공개 함수 직접 호출은 거부되는지 대표 함수로 확인한다.

Core별로 호출 대상이 구분되어도 `Ticker`와 세션의 최대 패킷 보관 개수는 프로세스에서 공유된다. 같은 프로세스에서 여러 서버의 동시 실행을 보장하지 않는다.

---

## 11. 치명 오류 통지 API

코어는 `RIO_CORRUPT_CQ`, RecvLogic wait 실패, recv logic event signal 실패, 세션 풀 반환 실패를 `ServerFatalError`로 저장하고 등록된 상위 레이어 callback에 전달한다. 코어 자체가 새 프로세스를 실행하거나 `StopServer()`를 자동 호출하지는 않는다.

callback은 worker thread에서 호출된다. callback 안에서 `StopServer()`를 동기 호출하면 자기 worker join 또는 끝나지 않는 I/O drain을 기다릴 수 있다. callback은 오류를 제어 스레드에 전달하고, 실제 재시작은 외부 supervisor가 수행해야 한다.

오류별 발생 조건, 전달 필드, 권장 운영 순서는 [[FatalErrorHandling|치명 오류 통지와 프로세스 재시작]]에서 확인한다.

---

## 12. NAT 환경의 고정 UDP 포트

`CORE`의 `UDP_PORT_START`와 `UDP_PORT_END`는 함께 지정한다. 모두 생략하면 운영체제가 임시 UDP 포트를 선택한다. 명시적 0, 범위 초과, 잘못된 값·중복 키, 역순 범위, `NUM_OF_SOCKET`보다 작은 범위는 거부한다.

```text
:CORE
{
    // 기존 필수 옵션과 함께 지정한다.
    UDP_PORT_START = 20000
    UDP_PORT_END = 21099
}
```

풀 슬롯 N은 `UDP_PORT_START + N`에 독점 바인딩하며 실패해도 다른 포트로 대체하지 않는다. 실패 로그에는 포트와 WSA 오류를 남긴다. 브로커는 실제 바인딩된 UDP 포트와 `CORE_IP`를 응답한다. `CORE_IP`는 클라이언트가 접근할 IPv4 광고 주소이며 소켓은 `INADDR_ANY`에 바인딩한다.

NAT는 외부·내부 UDP 번호를 같게 전달하고, 여러 서버 프로세스는 겹치지 않는 범위를 사용한다. TCP 브로커 포트도 별도로 열어야 한다. 범위는 실행 중 변경하지 않으며 기존 소켓 닫기·I/O 완료 대기·RIO 정리·풀 반환 순서에 따라 포트를 재사용한다. 프로토콜 버전과 패킷 형식은 바뀌지 않는다.


---

### `SendPacket`

```cpp
[[nodiscard]]
static bool SendPacket(const MultiSocketRUDPCore& core, SendPacketInfo* info)
```

전달된 `MultiSocketRUDPCore` 인스턴스를 통해 패킷 전송 작업을 수행한다. 내부적으로 코어의 전송 로직을 호출하여 처리한다.

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `core` | `const MultiSocketRUDPCore&` | 패킷 전송을 수행할 RUDP 코어 인스턴스 |
| `info` | `SendPacketInfo*` | 전송할 패킷의 상세 정보 |

**반환값**

| 반환값 | 조건 |
|--------|------|
| `true` | 패킷 전송 작업이 성공적으로 처리됨 |
| `false` | 전송 실패 또는 코어 내부의 오류 발생 |

> 반환값을 무시하면 컴파일 경고가 발생한다. 호출 측에서 반드시 검사해야 한다.

#### 주의사항
- `info` 파라미터는 `nullptr`이 아니어야 한다. `nullptr` 전달 시 미정의 동작(UB)이 발생할 수 있다.
- 본 함수는 `private` 접근 제한자가 적용되어 있으므로 클래스 내부에서만 호출 가능하다.


---

### `MarkSendPacketInfoErased`

```cpp
static void MarkSendPacketInfoErased(MultiSocketRUDPCore& core, SendPacketInfo* info, ThreadIdType threadId);
```

전달된 `SendPacketInfo`가 삭제되었음을 `MultiSocketRUDPCore`에 기록한다.

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `core` | `MultiSocketRUDPCore&` | 상태를 갱신할 RUDP 코어 인스턴스 |
| `info` | `SendPacketInfo*` | 삭제 처리할 패킷 정보 객체 |
| `threadId` | `ThreadIdType` | 호출 스레드 ID |

**반환값**: 없음.

**사전 조건**
- `info`는 `nullptr`이 아니어야 한다.

**주의사항**
- 해당 함수는 `private` 접근 제한자를 가지므로 클래스 내부에서만 호출 가능하다.


---

### `GetRIOFunctionTable`

```cpp
[[nodiscard]]
static RIO_EXTENSION_FUNCTION_TABLE GetRIOFunctionTable(const MultiSocketRUDPCore& core);
```

`MultiSocketRUDPCore` 인스턴스가 보유한 RIO(Registered I/O) 확장 함수 테이블을 반환한다.

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `core` | `const MultiSocketRUDPCore&` | RIO 함수 테이블을 조회할 코어 인스턴스 |

**반환값**: `RIO_EXTENSION_FUNCTION_TABLE` 구조체.

> 반환값을 무시하면 컴파일 경고가 발생한다. 호출 측에서 반드시 검사해야 한다.

#### 주의사항
- 본 함수는 `private` 접근 제한자로 선언되어 있어 외부에서 직접 호출할 수 없다. 클래스 내부 구현에서 RIO 관련 API를 호출하기 위한 용도로 사용된다.

## 관련 문서
- [[RUDPSession]] — 세션 상속 및 API 사용법
- [[Server/RUDPSessionBroker]] — TLS 세션 발급 상세
- [[ThreadModel]] — 스레드 그룹 상세 동작
- [[PacketProcessing]] — 수신 파이프라인
- [[RUDPSessionManager]] — 세션 풀 관리
- [[GettingStarted]] — 처음부터 서버 구축하기
- [[Troubleshooting]] — 자주 발생하는 문제와 해결
- [[FatalErrorHandling]] — 치명 오류 callback과 프로세스 재시작 연동
