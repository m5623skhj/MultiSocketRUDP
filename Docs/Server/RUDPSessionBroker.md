# RUDPSessionBroker

> TCP + TLS로 세션 정보를 발급하고, 이후 UDP 세션 접속을 위한 정보를 넘기는 서버 측 브로커다.

---

## 현재 생성자

```cpp
explicit RUDPSessionBroker(
    MultiSocketRUDPCore& inCore,
    ISessionReservationAccess& inSessionAccess,
    TLSHelper::ServerCertificateConfig inServerCertificateConfig);
```

즉 브로커는 현재 `storeName`, `subjectName` 두 문자열을 직접 받지 않는다.  
TLS 설정은 `ServerCertificateConfig`로 전달된다.

---

## 시작 흐름

`Start(listenPort, rudpSessionIP)`는 TCP 수신 소켓을 열고 워커 4개와 수락 스레드를 시작한다. 수락 스레드는 소켓과 수락 시각, 연결 ID 등으로 `PendingConnection`을 구성한다. 대기 큐가 32개로 가득 차면 새 연결을 닫는다.

## 클라이언트 처리

```cpp
void HandleClientConnection(const PendingConnection& inConnection, const std::stop_token& stopToken);
```

워커는 `inConnection`의 소켓을 담당한다. `stopToken`이 중지를 요청하면 진행 중인 소켓 작업을 종료할 수 있도록 중지 콜백이 작동한다.

1. `acceptedAt + TLSHelper::BROKER_NEGOTIATION_TIMEOUT`으로 마감 시각을 정한다. 수락 후 워커 큐에서 기다린 시간도 12초에 포함한다.
2. 연결별 `TLSHelperServer`에 마감 시각을 전달하고 인증서를 초기화한 뒤 TLS 핸드셰이크를 진행한다.
3. `ReceiveProtocolVersion`으로 암호화된 4바이트 big-endian 버전 `2`를 확인한다. 버전 불일치나 협상 실패 시 세션을 할당하지 않는다.
4. 남은 시간을 소켓에 적용한 뒤 `ReserveSession`으로 응답을 작성한다. `SendSessionInfoToClient`가 실패하고 세션 포인터가 있으면 `sessionAccess.AbortReservedSession(*session)`을 호출한다.

---

## 세션 예약

### 브로커의 `InitReserveSession`

```cpp
[[nodiscard]]
CONNECT_RESULT_CODE InitReserveSession(OUT RUDPSession& session) const;
```

`session`은 풀에서 확보한 세션이다. 브로커가 연결 상태를 먼저 확인한다. 이미 연결됐다면 `ALREADY_CONNECTED_SESSION`을 반환한다. 그 외에는 `BrokerCoreAccess::InitReserveSession(core, session)`을 통해 [Core의 예약 결과](MultiSocketRUDPCore.md#7-내부-동작--initreservesession)를 반환한다.

### `ReserveSession`의 결과 처리

| 단계 | 처리 |
|---|---|
| 세션 확보 | `BrokerCoreAccess::AcquireSession(core)`가 `nullptr`를 반환하면 `SERVER_FULL`로 응답한다. 획득이 차단된 경우도 포함한다. |
| 예약 | `InitReserveSession`의 결과가 `SUCCESS`일 때만 `InitSessionCrypto`로 키와 솔트를 준비한다. 암호화 초기화 실패는 `SESSION_KEY_GENERATION_FAILED`로 기록한다. |
| 성공 응답 | 버전과 결과 코드 뒤에 서버 주소·포트, 세션 ID, 키, 솔트를 기록한 다음 `sessionAccess.SetSessionReservedTime`으로 예약 시각을 갱신한다. |
| 실패 응답 | 버전과 결과 코드만 기록한다. 확보한 세션이 예약 상태이면 예약을 취소하고 그 밖의 상태이면 `DoDisconnect(DISCONNECT_REASON::BY_ERROR)`를 호출한다. |

`ReserveSession`이 반환하는 포인터만으로 예약 성공 여부를 알 수 없다. 응답에 기록된 결과 코드를 확인한다.

---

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

`SendSessionInfoToClient`는 헤더를 채운 뒤 응답을 암호화하고 `SendAll`로 전송한다. 각 송신에는 공통 마감 시각까지 남은 시간을 적용한다.

- `close_notify` 암호화에 성공하면 알림도 전송한다. 전송에 실패하면 `false`를 반환한다.
- 응답 전송 후 `close_notify` 암호화 자체가 실패하면 진단을 남기고 종료를 계속한다.
- `shutdown(clientSocket, SD_SEND)` 이후에는 상대방의 FIN을 기다리는 추가 수신 루프가 없다.

---

## 브로커 종료와 진단

`Stop()`은 listen 소켓을 닫고 accept 스레드를 중단·join한다. 이어서 모든 worker에 중지를 요청하고 `clientQueueLock` 안에서 대기 소켓을 먼저 닫은 뒤 worker들을 join한다. 대기 중 소켓을 현재 연결의 TLS 정리 완료 뒤까지 유지하지 않는다. 진행 중 핸드셰이크·버전 수신은 중지 토큰과 수신 제한을 관찰한다.

버전 거절은 `reason`, `expected_version`, `received_version` 또는 `unavailable`, `plain_bytes`, `socket_error`를 기록한다. 잘못된 버전을 실제로 해석한 경우와 버전을 받지 못한 경우를 구분한다. 핸드셰이크에 함께 들어온 애플리케이션 레코드는 `TakePendingHandshakeData()`로 먼저 처리한다.

같은 프로세스의 연결 ID를 기준으로 수락, 워커 대기, 인증서 초기화, 핸드셰이크, 버전 확인, 예약과 응답 전송을 추적한다. 서버와 클라이언트는 연결 ID를 각각 부여한다.

---

## 관련 문서

- [[TLSHelper]] - TLS 래퍼
- [[RUDPClientCore]] - 클라이언트 측 응답 파싱
- [[MultiSocketRUDPCore]] - 세션 예약 내부 경로
