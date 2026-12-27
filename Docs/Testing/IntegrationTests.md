# 통합·프로토콜 테스트

> 실제 서버와 별도 클라이언트 프로세스, TLS, UDP, timeout을 포함하는 검증 절차를 정리한다.

---

## 통합 테스트 실행

`IntegrationTest.exe`가 테스트 서버를 시작하고 `IntegrationClientHarness.exe`를 별도 프로세스로 실행한다.

```powershell
msbuild .\MultiSocketRUDP\MultiSocketRUDP.sln /t:IntegrationTest /p:Configuration=Debug /p:Platform=x64
.\MultiSocketRUDP\x64\Debug\IntegrationTest.exe
```

인증서 생성과 빌드를 함께 수행하려면 다음 스크립트를 사용한다.

```powershell
.\MultiSocketRUDP\Tool\BuildIntegrationTestAndRun.bat
```

`CreateDevTLSPfx.bat`는 `MultiSocketRUDP/IntegrationTest`에 `TestCert.pfx`와 `TestCert.cer`를 생성한다. `127.0.0.1`은 인증서 SAN에 들어 있다. 로컬에서는 [인증서 신뢰 조건](../Common/TLSHelper.md#개발테스트-인증서)을 별도로 확인한다. [CI](CI.md#통합-테스트-인증서)는 등록과 정리를 자동으로 수행한다.

---

## TLS 대기와 종료 검증

- `IdleAndIncompleteTlsConnectionsTimeOutAndWorkersAcceptNewClients`는 유휴 연결 4개 중 하나에 불완전한 TLS 레코드를 보낸다. 연결마다 대기 시간을 다시 부여하지 않고 공통 마감 시각까지 닫혔는지 확인한 뒤 새 클라이언트의 연결을 검증한다.
- `BROKER_CLOSE_TIMEOUT`은 서버 협상 제한 12초에 테스트 여유 2초를 더한 값이다. 서버 설정은 12초로 유지된다.
- `StopServerCancelsIdleTlsConnectionsAndClosesQueuedSockets`는 연결 8개로 워커와 대기 큐를 채우고 서버 종료 시 소켓이 닫히는지 검사한다. 검사에 실패해도 테스트 측 소켓을 닫아 종료 대기가 남지 않도록 한다.

## 시나리오 선택

| 시나리오 | 핵심 계약 |
|---|---|
| `connect` | TLS 세션 발급 후 UDP CONNECT와 연결 통계 |
| `reserve-timeout` | CONNECT가 없는 예약 세션의 풀 반환. 테스트 전용 시간 조정이 가능한 Debug에서만 수행한다. |
| `echo` | 요청·응답 payload 왕복 |
| `ping` | 등록된 애플리케이션 handler를 통한 Ping/Pong 왕복 |
| `drop-ack` | ACK 누락 후 재전송 한계 disconnect |
| `disconnect` | 명시적 disconnect와 release 통계 |
| `stop` | 클라이언트 stop의 정상 종료 |
| `multi-echo` | 복수 클라이언트 동시 왕복 |
| `ordered-burst` | 연속 요청의 순서 보장 |
| `unreliable-only` | 비신뢰성 전용 왕복과 인증된 수신 기반 생존 검사 |
| `mixed-channels` | 신뢰성·비신뢰성 채널을 함께 사용할 때의 독립 순서와 응답 |
| `unreliable-checks` | C++ 클라이언트의 큐 교체·번호·수신 API 자체 검사 |
| `concurrent-echo-disconnect` | 복수 worker의 동시 송수신·연결 해제 경합 |

추가 회귀 테스트는 클라이언트 재시작 중 이전 직렬화 거부·동시 Stop 완료 대기, CONNECT 재전송 한도 후 자동 정리, TLS 유휴·불완전 수신 제한과 핸드셰이크 잔여 데이터 보존을 다룬다. 현재 목록은 `IntegrationTest.exe --gtest_list_tests`로 확인한다.

실패 재현에는 단일 filter를 우선 사용한다.

```powershell
.\MultiSocketRUDP\x64\Debug\IntegrationTest.exe --gtest_filter=IntegrationFixture.ConnectHandshakeCompletesAndSessionCountsUpdate
```

### 타이밍과 thread-safety 주의

- timeout을 너무 짧게 잡으면 CI runner 부하에 따라 flaky해질 수 있다.
- reserved timeout, retransmission timeout, alive check 주기는 함께 검토한다.
- 테스트 종료 전에 background thread와 child process가 모두 정리됐는지 확인한다.
- 공유 통계는 최종 값만 기다리지 말고 어떤 이벤트 이후 값이 유효해지는지 명시한다.

---

## C++/C# 프로토콜 상호운용

`MultiSocketRUDP/CoreTest/ProtocolInteropV2Vector.json`의 10개 vector를 C++ `PacketCryptoTest`와 C# `ProtocolInteropTest`가 함께 사용한다. 키, salt, sequence, 신뢰성·비신뢰성 방향, core/full 구분, packet type, packet ID, 평문과 예상 패킷이 양쪽에서 일치해야 한다.

```powershell
msbuild .\MultiSocketRUDP\MultiSocketRUDP.sln /t:CoreTest /p:Configuration=Debug /p:Platform=x64
.\MultiSocketRUDP\x64\Debug\CoreTest.exe --gtest_filter=PacketCryptoTest.AesGcmMatchesProtocolV2GoldenVectors

dotnet build .\MultiSocketRUDPBotTester\MultiSocketRUDPBotTester.sln --configuration Debug
dotnet run --project .\MultiSocketRUDPBotTester\ProtocolInteropTest\ProtocolInteropTest.csproj --configuration Debug
```

앞의 첫 두 명령은 C++ vector consumer를, 뒤의 두 명령은 C# vector consumer를 검증한다. `BotTester.yml`은 C# 쪽만 실행하며, 공용 vector가 변경되면 `CI.yml`의 경로 분류가 Native GTest와 BotTester workflow를 모두 호출한다.

패킷 오프셋, nonce, AAD, AuthTag, byte order를 변경하면 일반 통합 테스트 성공만으로는 충분하지 않다. 공용 vector와 양쪽 구현을 함께 갱신하고 C++·C# 테스트를 모두 실행한다.

---

## 더 자세히 보기

- [테스트 상세 레퍼런스 — 통합 테스트](TestingReference.md#통합-테스트)
- [테스트 상세 레퍼런스 — 프로토콜 상호운용](TestingReference.md#cc-프로토콜-상호운용-테스트)
- [CryptoSystem](../Common/CryptoSystem.md)
- [SessionLifecycle](../Server/SessionLifecycle.md)
