# RUDPSessionBroker

> TCP + TLS로 세션 정보를 발급하고, 이후 UDP 세션 접속을 위한 정보를 넘기는 서버 측 브로커다.

---

## 현재 생성자

```cpp
RUDPSessionBroker(
    MultiSocketRUDPCore& inCore,
    ISessionReservationAccess& inSessionAccess,
    TLSHelper::ServerCertificateConfig inServerCertificateConfig);
```

즉 브로커는 현재 `storeName`, `subjectName` 두 문자열을 직접 받지 않는다.  
TLS 설정은 `ServerCertificateConfig`로 전달된다.

---

## 시작 흐름

`Start(listenPort, rudpSessionIP)`는 아래를 수행한다.

1. `OpenSessionBrokerSocket(listenPort)`
2. 워커 thread pool 4개 시작
3. `sessionBrokerThread` 시작
4. `accept()`로 들어온 클라이언트를 큐에 적재
5. 워커가 `HandleClientConnection(clientSocket, rudpSessionIP, stopToken)` 처리

#### `HandleClientConnection`

```cpp
void HandleClientConnection(SOCKET clientSocket, const std::string& rudpSessionIP, const std::stop_token& stopToken);
```

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `clientSocket` | `SOCKET` | 연결된 클라이언트 소켓 |
| `rudpSessionIP` | `const std::string&` | 세션의 IP 주소 |
| `stopToken` | `const std::stop_token&` | 스레드 중단 제어를 위한 토큰 |
## 클라이언트 처리

각 연결은 worker thread에서 아래 흐름으로 처리한다.

1. `TLSHelperServer localTlsHelper(serverCertificateConfig)`
2. `localTlsHelper.Initialize()`
3. `localTlsHelper.Handshake(clientSocket, stopToken)`
4. `ReceiveProtocolVersion(clientSocket, RUDP_PROTOCOL_VERSION, stopToken)`
5. `ReserveSession(sendBuffer, rudpSessionIP)`
6. `SendSessionInfoToClient(clientSocket, localTlsHelper, sendBuffer)`
7. 전송 실패 시 `sessionAccess.AbortReservedSession(*session)`

버전은 TLS 레코드 안의 4바이트 big-endian 값이며 현재 상수는 `2`다. 누락·불일치·5초 deadline 초과·중지 요청이면 세션을 예약하기 전에 연결을 종료한다.

핵심은 TLS helper가 "브로커 전역 1개"가 아니라 "연결당 1개"라는 점이다.

---

## 세션 예약

### `InitReserveSession`

```cpp
[[nodiscard]]
CONNECT_RESULT_CODE InitReserveSession(OUT RUDPSession& session) const;
```

세션을 예약 상태로 초기화한다.

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `session` | `RUDPSession&` | **[출력]** 초기화할 세션 인스턴스 |

**반환값**: 작업 결과 코드(`CONNECT_RESULT_CODE`). 반환값을 무시하면 컴파일 경고가 발생한다. 호출 측에서 반드시 검사해야 한다.

`ReserveSession(...)`는 아래를 수행한다.

1. `AcquireSession()`
2. `InitReserveSession(*session)`
3. `InitSessionCrypto(*session)`
4. `sendBuffer << RUDP_PROTOCOL_VERSION << connectResultCode`
5. 성공 시 `serverIp`, `port`, `sessionId`, `sessionKey`, `sessionSalt` 기록
6. 실패 시 예약 상태는 `AbortReservedSession()`, 그 밖의 상태는 `DoDisconnect(DISCONNECT_REASON::BY_ERROR)`로 정리
## 세션 정보 페이로드

현재 브로커 응답의 결과 코드는 `1B`다.

```text
[HeaderCode 1B]
[PayloadLen 2B]
[Reserved 2B]
[RUDP_PROTOCOL_VERSION 4B, little-endian]
[CONNECT_RESULT_CODE 1B]
[serverIp string]
[serverPort 2B]
[sessionId 2B]
[sessionKey 16B]
[sessionSalt 16B]
```

공통 `NetBuffer` header는 총 5B다. `ReserveSession()`은 기본 write offset 5부터 버전 4바이트와 결과 코드 1바이트를 기록하고, `PacketCryptoHelper::SetHeader()`가 offset 0의 code와 offset 1~2의 payload length를 채운다. 결과 코드를 offset 3에서 읽으면 안 된다.

예전 문서의 `CONNECT_RESULT_CODE 4B` 설명은 현재 코드와 맞지 않는다.

---

## TLS 종료

`SendSessionInfoToClient(...)`는 아래 순서로 마무리한다.

1. `PacketCryptoHelper::SetHeader(sendBuffer)`
2. `localTlsHelper.EncryptData(...)`
3. `SendAll(...)`
4. `localTlsHelper.EncryptCloseNotify(...)`
5. `SendAll(...)`
6. `shutdown(clientSocket, SD_SEND)`
7. 짧은 `recv(...)` 루프로 FIN 정리

---

## 브로커 종료와 진단

`Stop()`은 listen 소켓을 닫고 accept 스레드를 중단·join한다. 이어서 모든 worker에 중지를 요청하고 `clientQueueLock` 안에서 대기 소켓을 먼저 닫은 뒤 worker들을 join한다. 대기 중 소켓을 현재 연결의 TLS 정리 완료 뒤까지 유지하지 않는다. 진행 중 핸드셰이크·버전 수신은 중지 토큰과 수신 제한을 관찰한다.

버전 거절은 `reason`, `expected_version`, `received_version` 또는 `unavailable`, `plain_bytes`, `socket_error`를 기록한다. 잘못된 버전을 실제로 해석한 경우와 버전을 받지 못한 경우를 구분한다. 핸드셰이크에 함께 들어온 애플리케이션 레코드는 `TakePendingHandshakeData()`로 먼저 처리한다.

## 문서상 주의점

- 현재 브로커 생성자는 `ServerCertificateConfig` 기반이다.
- 현재 TLS helper는 per-connection 인스턴스로 생성된다.
- `ReserveSession()` 실패 시 세션 정리 흐름까지 포함한다.
- TLS 핸드셰이크 뒤 프로토콜 버전 `2`를 먼저 검증한다.
- 세션 정보 응답은 동일한 버전 4바이트 뒤에 1바이트 결과 코드를 둔다.

---


---

### `InitReserveSession`

```cpp
[[nodiscard]]
static CONNECT_RESULT_CODE InitReserveSession(const MultiSocketRUDPCore& core, RUDPSession& session)
```

`MultiSocketRUDPCore`를 사용하여 세션의 예약을 초기화한다. 내부적으로는 `core` 객체의 초기화 로직을 호출하여 세션 상태를 준비한다.

| 파라미터 | 타입 | 설명 |
|----------|------|------|
| `core` | `const MultiSocketRUDPCore&` | 세션 초기화에 사용할 RUDP 코어 인스턴스 |
| `session` | `RUDPSession&` | 초기화할 대상 세션 |

**반환값**: `CONNECT_RESULT_CODE` 열거형을 통해 초기화 성공 또는 실패 원인을 반환한다.

> **주의:** `[[nodiscard]]`가 지정되어 있으므로 반환값을 무시하면 컴파일 경고가 발생한다. 호출 측에서 반드시 검사해야 한다.

#### 내부 메서드 주의사항
본 함수는 `private` 접근 제한자 하에 있으므로, 클래스 내부의 핵심 로직에서만 호출된다. 외부에서 직접 호출할 수 없으며, `MultiSocketRUDPCore`를 통한 세션 생명주기 관리 프로세스 안에서 동작한다.

## 관련 문서

- [[TLSHelper]] - TLS 래퍼
- [[RUDPClientCore]] - 클라이언트 측 응답 파싱
- [[MultiSocketRUDPCore]] - 세션 예약 내부 경로
