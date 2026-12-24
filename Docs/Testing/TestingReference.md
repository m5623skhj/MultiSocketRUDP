# 테스트 상세 레퍼런스

> 기존 통합 문서의 상세 코드 해설과 운영 메모를 보존한 레퍼런스다.
> 일반적인 실행 경로는 상위 [[Testing|테스트 허브]]에서 목적에 맞는 문서를 먼저 선택한다.

> MultiSocketRUDP의 유닛 테스트와 통합 테스트 구성, 실행 방법, CI 주의점을 정리한다.

---

## 테스트 구성

현재 검증 도구는 다섯 범위로 구성한다.

- `CoreTest`
  - 서버 코어 내부 컴포넌트를 대상으로 하는 GoogleTest 기반 유닛 테스트
  - 패킷 매니저, 흐름 제어, 수신 윈도우, IO 핸들러, 패킷 프로세서, 세션 상태 머신 등을 검증
- `IntegrationTest`
  - 실제 서버 코어와 클라이언트 하네스를 함께 실행하는 통합 테스트
  - TLS 세션 브로커, UDP CONNECT, 요청/응답, 클라이언트 disconnect/stop, 재전송 실패 disconnect, 다중 클라이언트, 순서 보장 흐름을 검증
- `ProtocolInteropTest`
  - BotTester의 C# 패킷 암호화 구현을 검증하는 실행형 테스트
  - C++ CoreTest와 10개의 공용 protocol vector를 사용해 신뢰성·비신뢰성 방향과 core/full packet별 AES-GCM 결과 호환성을 검증
- `MultiSocketRUDPBotTester.UnitTests`
  - BotTester의 저장소, 암호화, graph, 실행 통계, AI 응답 파서, 조건 평가, 패킷 schema, 손실 시뮬레이터를 검증하는 xUnit 프로젝트
- `MultiSocketRUDPBotTester.RttBenchmark`
  - Release 서버와 전용 콘솔 클라이언트를 별도 프로세스로 실행해 0%·10% 유실 조건과 신뢰성·비신뢰성 채널의 RTT·응답률 추세를 수집하는 성능 벤치마크
  - 기능 정합성 테스트가 아니라 P95/P99 회귀 후보를 찾기 위한 정보성 측정

`IntegrationClientHarness`는 `IntegrationTest`가 별도 프로세스로 실행하는 테스트용 클라이언트 실행 파일이다.

---

## 유닛 테스트

프로젝트:

```text
MultiSocketRUDP/CoreTest/CoreTest.vcxproj
```

주요 테스트 범위:

- `PacketManagerTest`
- `PacketCryptoTest`
- `CryptoHelperTest`
- `RUDPFlowControllerTest`
- `RUDPFlowManagerTest`
- `RUDPIOHandlerTest`
- `RUDPPacketProcessorTest`
- `RUDPReceiveWindowTest`
- `RUDPThreadManagerTest`
- `RetransmissionTimeoutEstimatorTest`
- `RingBufferTest`
- `SendPacketInfoTest`
- `ServerUtilityTypesTest`
- `RUDPSessionTest`
- `RUDPSessionManagerTest`
- `SessionCryptoContextTest`
- `SessionPacketOrdererTest`
- `SessionRIOContextTest`
- `SessionSendContextTest`
- `SessionStateMachineTest`
- `TickerTimerEventTest`

최근 보강된 `CoreTest` 검증 포인트:

- `RUDPPacketProcessorTest`
  - `PacketCryptoHelper`의 실제 AES-GCM encode/decode 경로를 사용해 `SEND_TYPE` 수신 성공 시 `OnRecvPacket` 호출과 TPS 증가를 검증한다.
  - `SEND_TYPE` 복호화가 성공했더라도 세션의 `OnRecvPacket` 처리 결과가 실패이면 TPS가 증가하지 않는지 검증한다.
  - `SEND_REPLY_TYPE` 복호화 성공 시 `OnSendReply`로 전달되는지 검증한다.
  - UDP 주소 버퍼가 `sockaddr_in`보다 짧은 경우, 패킷 본문 처리 전에 조기 반환되는지 검증한다.
- `RUDPSessionManagerTest`
  - 유효하지 않은 `sessionId` 반환 요청을 거부한다.
  - 두 해제 상태가 아닌 세션 반환 요청을 거부한다.
  - `BY_RETRANSMISSION` disconnect가 전체 disconnect 및 retransmission disconnect 통계를 함께 증가시키는지 검증한다.
  - `BY_ABORT_RESERVED`는 연결된 세션의 disconnect 통계로 계산하지 않는지 검증한다.
- `ServerUtilityTypesTest`
  - `IOContext`, `RecvBuffer`, `PacketSequenceSetKey`의 초기화·순서 계약을 검증한다.
  - `DatagramLossSimulator`의 0%/100% 경계와 같은 seed 재현성을 검증한다.
  - 초기화 전 `RIOManager` API가 RIO 함수를 호출하지 않고 안전한 실패값을 반환하는지 검증한다.
- `RUDPSessionTest`, `RUDPIOHandlerTest`, `SendPacketInfoTest`
  - 세션의 잘못된 상태·packet ID·owner generation 경계와 ACK 정리를 검증한다.
  - 재전송 scheduler의 참조 카운트, stale version, erased entry 정리를 검증한다.
  - RIO buffer 등록 실패와 잘못된 소켓에서 context 및 I/O mode가 원복되는지 검증한다.

빌드:

```powershell
msbuild .\MultiSocketRUDP\MultiSocketRUDP.sln /t:CoreTest /p:Configuration=Debug /p:Platform=x64
```

실행:

```powershell
.\MultiSocketRUDP\x64\Debug\CoreTest.exe
```

---

## BotTester 유닛 테스트

프로젝트:

```text
MultiSocketRUDPBotTester/MultiSocketRUDPBotTester.UnitTests/MultiSocketRUDPBotTester.UnitTests.csproj
```

테스트 수는 생성 파일과 `[Theory]` 데이터에 따라 달라지므로 고정 수치로 관리하지 않는다. 아래 명령으로 현재 선언을 확인하고 실제 실행 건수는 테스트 실행 결과에서 확인한다.

```powershell
rg -n "\[(Fact|Theory)\]" .\MultiSocketRUDPBotTester\MultiSocketRUDPBotTester.UnitTests -g "*Tests.cs"
```

| 테스트 파일 | 주요 범위 |
|-------------|-----------|
| `BufferStoreTests.cs` | 송신/보류 저장소 순서, 중복 처리, snapshot, 병렬 추가·제거, 타임스탬프 |
| `NetBufferCryptoTests.cs` | little-endian 직렬화, packet layout, AES-GCM 왕복, 변조·잘못된 키/방향 거부, nonce |
| `GraphTests.cs` | graph 검증, 순환·깊이, fluent builder, node builder registry와 설정 변환 |
| `RuntimeStatsTriggerTests.cs` | runtime context, 실행 통계, trigger 조건과 동시 갱신 |
| `ServicesAndPolicyTests.cs` | AI 응답 parsing, tree policy, 조건 평가, 손실 시뮬레이터, packet schema |
| `ActionExecutionTests.cs` | action chain·분기·순환 차단, packet wait, 변수·assert·random/custom action 실행 |
| `BotPolicyRegressionTests.cs` | packet 후보, AI child 경로, schema·validator 및 pending task 회귀 |
| `NetBufferBoundaryTests.cs` | read/write 경계, 문자열 최대 길이, 짧거나 길이가 불일치한 패킷 거부 |
| `RudpPureComponentsTests.cs` | broker 응답 parsing, datagram framing, 수신 순서·waiter·RTT 통계 |
| `RttBenchmarkAggregationTests.cs` | 여러 RTT run의 Average/P95/P99/Max 중앙값 집계 |
| `BotTestCompletionTrackerTests.cs` | setup/disconnect 완료 시점, 완료 알림 1회 보장, 취소와 동시 disconnect 처리 |
| `BotRttSampleCollectorTests.cs` | RTT 요약, 빈 표본 결과, 동시 표본 수집 |
| `ChannelRttTests.cs` | 비신뢰성 단독·혼합 채널 RTT 표본, 중복 응답, 응답률 집계 |
| `RttStressBenchmarkTests.cs` | 폐루프 stress 옵션 검증, histogram과 결과 집계 |
| `GeneratedPacketPayloadTests.g.cs`, `GeneratedPacketSchemaPayloadTests.g.cs`, `PacketFieldCodecTests.cs` | 생성 패킷·중첩 스키마·실제 송신 노드의 바이트 형식 |
| `UnreliableChannelTests.cs` | 비신뢰성 큐 교체, 번호·nonce 분리, 수신 순서, 생존 검사와 종료 경합 |

실행:

```powershell
dotnet test .\MultiSocketRUDPBotTester\MultiSocketRUDPBotTester.UnitTests\MultiSocketRUDPBotTester.UnitTests.csproj --configuration Debug
```

테스트는 WPF 타입을 참조하므로 target framework는 `net9.0-windows7.0`이며 `UseWPF`가 활성화되어 있다. static registry나 schema를 변경하는 테스트는 원래 상태를 복원해야 하며, test assembly는 병렬 실행을 비활성화한다.

---

## 통합 테스트

프로젝트:

```text
MultiSocketRUDP/IntegrationTest/IntegrationTest.vcxproj
MultiSocketRUDP/IntegrationClientHarness/IntegrationClientHarness.vcxproj
```

통합 테스트는 `IntegrationTest.exe`가 테스트 서버를 시작하고, `IntegrationClientHarness.exe`를 별도 프로세스로 실행해 클라이언트 시나리오를 검증한다.

현재 시나리오:

- `connect`
  - SessionBroker에서 세션 정보를 받은 뒤 CONNECT 핸드셰이크가 완료되는지 검증
  - 서버 connected session count와 `OnConnected` 통계 증가를 확인
- `reserve-timeout`
  - 세션을 예약만 하고 CONNECT를 보내지 않는 클라이언트 흐름 검증
  - Debug 빌드에서 reserved session timeout을 낮춰 unused pool로 반환되는지 확인
- `echo`
  - 클라이언트가 문자열 요청 패킷을 보내고 서버 응답을 받는 왕복 흐름 검증
  - 서버가 마지막 echo payload를 정확히 기록했는지 확인
- `ping`
  - 등록된 애플리케이션 packet handler를 통해 Ping을 처리하고 Pong이 왕복되는지 검증
- `drop-ack`
  - 클라이언트가 데이터 패킷 reply 자동 응답을 끈 뒤 서버 재전송 실패 disconnect를 검증
- `disconnect`
  - 클라이언트가 `DisconnectClient()`를 호출한 뒤 서버 disconnect/release 통계와 connected session count 정리를 검증
- `stop`
  - 클라이언트가 연결 후 `StopClient()`로 종료될 때 harness가 강제 종료 없이 정상 완료되는지 검증
- `multi-echo`
  - 여러 클라이언트가 동시에 연결하고 echo 요청/응답을 수행하는 흐름을 검증
- `ordered-burst`
  - 클라이언트가 순서가 있는 요청 5개를 연속 전송하고 응답 순서가 유지되는지 검증

빌드:

```powershell
msbuild .\MultiSocketRUDP\MultiSocketRUDP.sln /t:IntegrationTest /p:Configuration=Debug /p:Platform=x64
```

실행:

```powershell
.\MultiSocketRUDP\x64\Debug\IntegrationTest.exe
```

각 시나리오는 실제 서버와 별도 client harness 프로세스를 시작하고 timeout·재전송 대기까지 수행하므로 전체 suite는 수 분이 걸릴 수 있다. 특정 시나리오만 확인할 때는 GoogleTest filter를 사용한다.

```powershell
.\MultiSocketRUDP\x64\Debug\IntegrationTest.exe --gtest_filter=IntegrationFixture.ConnectHandshakeCompletesAndSessionCountsUpdate
```

또는 빌드와 인증서 생성을 포함한 스크립트를 사용한다.

```powershell
.\MultiSocketRUDP\Tool\BuildIntegrationTestAndRun.bat
```

---

비신뢰성 전용·혼합 채널, 동시 송수신·해제와 풀 재사용, 재시작 중 이전 직렬화 거부·동시 Stop 완료 대기, CONNECT 재전송 소진 정리도 검증한다. TLS 미수신·불완전 연결 제한, 종료 시 대기 소켓 닫기, 핸드셰이크와 함께 받은 전체·부분 버전 레코드 보존 테스트도 포함한다. 정확한 이름은 `--gtest_list_tests`로 확인한다.

## C++/C# 프로토콜 상호운용 테스트

공용 vector:

```text
MultiSocketRUDP/CoreTest/ProtocolInteropV2Vector.json
```

C++ `PacketCryptoTest`와 C# `ProtocolInteropTest`가 같은 키, salt, sequence, 방향, core/full 구분, packet type, packet ID, 평문 및 예상 패킷을 읽는다. 현재 10개 vector는 신뢰성 네 방향과 비신뢰성 두 방향, core/full 조합을 포함한다.

C++과 C# vector consumer를 각각 실행한다.

```powershell
msbuild .\MultiSocketRUDP\MultiSocketRUDP.sln /t:CoreTest /p:Configuration=Debug /p:Platform=x64
.\MultiSocketRUDP\x64\Debug\CoreTest.exe --gtest_filter=PacketCryptoTest.AesGcmMatchesProtocolV2GoldenVectors

dotnet build .\MultiSocketRUDPBotTester\MultiSocketRUDPBotTester.sln --configuration Debug
dotnet run --project .\MultiSocketRUDPBotTester\ProtocolInteropTest\ProtocolInteropTest.csproj --configuration Debug
```

`BotTester.yml`은 C# consumer만 실행한다. 공용 vector가 변경되면 `CI.yml`이 Native GTest와 BotTester workflow를 모두 호출해 양쪽을 검증한다.

---

## TLS 테스트 인증서

통합 테스트는 PFX 인증서 파일을 사용한다.

```text
MultiSocketRUDP/IntegrationTest/TestCert.pfx
```

이 파일은 저장소에 커밋하지 않는다. 아래 스크립트는 서버 PFX만 생성한다. 현재 C++ 클라이언트가 요구하는 신뢰 루트와 접속 DNS/IP 이름은 별도 준비가 필요하며 스크립트만 실행하면 모든 TLS 통합 테스트가 통과한다는 보장은 없다. [TLS 인증서 전제 조건](../Common/TLSHelper.md#개발테스트-인증서)을 함께 확인한다.

```powershell
.\MultiSocketRUDP\Tool\ForTLS\CreateDevTLSPfx.bat
```

GitHub Actions에서는 `GoogleTest.yml`에서 테스트 전에 이 스크립트를 실행한다.

```yaml
- name: Generate IntegrationTest certificate
  shell: cmd
  run: MultiSocketRUDP\Tool\ForTLS\CreateDevTLSPfx.bat
```

---

## CI 흐름

PR 필수 CI는 dispatcher의 선택적 actionlint job과 두 개의 재사용 workflow로 구성한다.

```text
.github/workflows/CI.yml          # 변경 경로 분류, workflow lint 및 최종 상태 집계
.github/workflows/GoogleTest.yml  # C++ Native 테스트
.github/workflows/BotTester.yml   # C# BotTester 빌드 및 프로토콜 테스트
```

RTT 성능 측정과 기타 PR 자동화는 별도 workflow로 실행한다.

```text
.github/workflows/RttBenchmark.yml          # Release RTT 측정 및 공식 이력 갱신
.github/workflows/GeminiPRCommoentBot.yml # PR AI 리뷰 status
.github/workflows/docs-bot.yml             # schedule/label/manual 문서 자동화
```

`CI.yml`은 모든 PR에서 실행되고 변경 파일을 기준으로 필요한 workflow만 호출한다.

프로토콜 관련 경로는 C++·BotTester 검사를 함께 실행하고 생성 결과 동기화도 확인한다. 네트워크·콘텐츠·버퍼·생성기 경로가 이 분류에 포함된다. 정확한 표는 [CI 가이드의 변경 경로별 실행 범위](CI.md#변경-경로별-실행-범위), 실제 조건은 `.github/workflows/CI.yml`을 기준으로 확인한다.

같은 PR에 새 commit이 올라오면 PR 번호 기반 concurrency가 이전 실행을 취소한다. workflow 파일이 하나라도 변경되면 actionlint가 전체 `.github/workflows/**`를 검사한다.

### Native GTest

1. submodule 포함 checkout
2. NuGet restore
3. IntegrationTest 인증서 생성
4. GoogleTest 및 solution Debug x64 빌드
5. `CoreTest.exe` 실행
6. `--gtest_list_tests`로 IntegrationTest 목록을 구한 뒤 테스트별 별도 프로세스 실행
7. 실행별 XML과 exit code 검증
8. CoreTest 10분, 개별 IntegrationTest 180초 초과 시 프로세스 트리 종료
9. 실패 테스트만 retry하며 IntegrationTest는 재시도에서도 테스트별 독립 프로세스 유지
10. PR comment와 OpenCppCoverage 결과 갱신

### BotTester

1. .NET 9 설정
2. `MultiSocketRUDPBotTester.sln` 전체 빌드
3. `MultiSocketRUDPBotTester.UnitTests.csproj` xUnit 테스트 실행
4. `ProtocolInteropTest.csproj` 빌드 및 실행
5. C# 결과가 공용 `ProtocolInteropV2Vector.json`의 예상 패킷과 일치하는지 검증

C++ consumer는 Native GTest의 `PacketCryptoTest.AesGcmMatchesProtocolV2GoldenVectors`가 검증한다.

### RTT Benchmark

`RttBenchmark.yml`은 Windows hosted runner에서 서버를 MSVC x64 Release `/O2`로 빌드하고, `RUDP_RTT_BENCHMARK_BUILD`로 IO worker sleep을 제거한다. 측정 중에는 hosted runner CPU 경합을 줄이기 위해 서버 `THREAD_COUNT`를 1로 고정하며 0%와 TX/RX 각각 10% 유실 시나리오, 비신뢰성 단독·신뢰성 기준·혼합 채널 시나리오를 순차 측정한다.

- PR은 같은 runner에서 기준 커밋과 PR을 순차 측정하고 P95/P99 변화율과 채널별 응답률을 Job Summary와 PR 코멘트에 표시
- `main` push: 측정 후 `benchmark-data` 브랜치의 RTT·채널 JSON 이력과 최근 10회 SVG 그래프를 자동 갱신
- 수동 실행: 진단 결과와 artifact만 만들고 공식 이력은 변경하지 않음

측정 조건, 변화율 해석, 권한 및 실패 조사 절차는 [CI 가이드 — RTT 성능 벤치마크](CI.md#rtt-성능-벤치마크)를 따른다. 로컬 실행과 결과 파일 형식은 [RTT Benchmark 자동화](../../Scripts/RTTBenchmark/README.md)에 정리되어 있다.

### 필수 체크

Branch protection의 필수 체크는 최종 집계 job인 `build-and-test` 하나로 설정한다. 이 이름은 기존 branch protection과의 호환성을 위해 고정한다.

`build-and-test`는 모든 PR에서 항상 생성되며 다음 규칙으로 결과를 판정한다.

- 변경 경로상 필요한 테스트와 actionlint가 모두 성공하면 성공
- 관련 없는 테스트가 skip되면 성공
- 필요한 테스트가 실패, 취소 또는 비정상 skip되면 실패
- 변경 경로 분류가 실패하면 실패

`Expected — Waiting for status to be reported`가 계속 표시되면 branch protection이 더 이상 생성되지 않는 과거 check 이름을 요구하는지 확인한다. Repository settings의 required checks에는 `build-and-test`만 남기고 `CI Gate`, `Native GTest`, `Native GTest / build-and-test`, `BotTester Protocol Interop` 같은 이전 항목은 제거한다.

AI 리뷰 status는 필수 체크로 사용하지 않는다. 현재 `GeminiPRCommoentBot.yml`은 status context `ai-review-check`를 보고하지만, Gemini API의 일시적 503, rate limit, 응답 형식 실패 같은 외부 서비스 상태에 영향을 받을 수 있으므로 PR merge gate가 아니라 보조 리뷰 신호로만 사용한다.

서브모듈 checkout은 full fetch를 사용한다.

```yaml
submodules: recursive
fetch-depth: 0
```

---

## 파일 추가 주의

현재 `.gitignore`에는 광범위한 `*.cpp` ignore 규칙이 있다. 새 테스트 `.cpp` 파일을 추가하면 Git에 자동으로 잡히지 않을 수 있다.

프로젝트 파일에서 참조하는 새 `.cpp` 파일은 반드시 추적 상태를 확인한다.

```powershell
git status --short --ignored -- <path>
git ls-files -- <path>
```

ignored 상태인 테스트 소스는 필요한 파일만 강제로 추가한다.

```powershell
git add -f <path>
```

빌드 로그에서 아래 오류가 나오면 프로젝트 파일이 참조하는 소스가 원격 커밋에 포함되지 않은 상태일 가능성이 높다.

```text
error C1083: Cannot open source file
```

---

## 스레드와 타이밍 주의

통합 테스트는 실제 서버/클라이언트 스레드, UDP 소켓, TLS 핸드셰이크, 재전송 타이머를 사용한다.

- timeout 값을 너무 짧게 잡으면 CI runner 부하에 따라 flaky해질 수 있다.
- reserved session timeout, retransmission timeout, alive check 주기를 함께 고려해야 한다.
- 실패 재현 시에는 단일 테스트 필터로 먼저 확인한다.

```powershell
.\MultiSocketRUDP\x64\Debug\IntegrationTest.exe --gtest_filter=IntegrationFixture.RequestResponseRoundTripReturnsExpectedPayload
```

---

## 관련 파일

- `MultiSocketRUDP/CoreTest`
- `MultiSocketRUDP/IntegrationTest`
- `MultiSocketRUDP/IntegrationClientHarness`
- `MultiSocketRUDP/Tool/ForTLS/CreateDevTLSPfx.bat`
- `.github/workflows/CI.yml`
- `.github/workflows/GoogleTest.yml`
- `.github/workflows/BotTester.yml`
- `.github/workflows/RttBenchmark.yml`
- `MultiSocketRUDPBotTester/ProtocolInteropTest`
- `MultiSocketRUDPBotTester/MultiSocketRUDPBotTester.UnitTests`
- `MultiSocketRUDPBotTester/MultiSocketRUDPBotTester.RttBenchmark`
- `Scripts/RTTBenchmark`

---

## 통합 테스트 상세

`IntegrationTest.exe`는 테스트 서버를 직접 시작하고, `IntegrationClientHarness.exe`를 별도 프로세스로 실행해 실제 클라이언트 시나리오를 검증한다.

```text
IntegrationTest
  - 테스트 서버 시작
  - 임시 옵션 파일 생성
  - IntegrationClientHarness 프로세스 실행
  - 서버 통계와 클라이언트 종료 코드를 검증

IntegrationClientHarness
  - TestableRUDPClient 래퍼 사용
  - connect, reserve-timeout, echo, ping, drop-ack, disconnect, stop, multi-echo, ordered-burst 시나리오 실행
```

### IntegrationClientHarness

`MultiSocketRUDP/IntegrationClientHarness/main.cpp`의 테스트 실행 진입점이다.

| 함수 | 역할 |
|------|------|
| `GetOptionPath` | 실행 파일 위치 기준으로 기본 옵션 파일 경로를 만든다. |
| `GetArgumentValue` | `--client-core-option`, `--client-session-getter-option`, `--scenario` 같은 CLI 옵션 값을 읽는다. |
| `RunConnectScenario` | 클라이언트를 자동 CONNECT 모드로 시작하고 연결 완료를 기다린다. |
| `RunReserveOnlyScenario` | CONNECT를 보내지 않는 클라이언트를 시작해 서버의 reserved session timeout 흐름을 검증한다. |
| `RunEchoScenario` | 문자열 요청 패킷을 보내고 동일 payload 응답을 기다린다. |
| `RunPingScenario` | Ping을 보내고 등록된 애플리케이션 handler가 반환한 Pong을 기다린다. |
| `RunDropAckScenario` | 데이터 패킷 reply를 비활성화해 서버 retransmission disconnect 흐름을 유도한다. |
| `RunDisconnectScenario` | 연결 후 `DisconnectClient()`를 호출해 서버 release 흐름을 유도한다. |
| `RunStopScenario` | 연결 후 `StopClient()`만 호출해 클라이언트 종료 정리를 검증한다. |
| `RunMultiEchoScenario` | 지정한 수의 클라이언트를 동시에 시작하고 각 클라이언트의 echo 왕복을 검증한다. |
| `RunOrderedBurstScenario` | 순서가 있는 요청 5개를 연속 전송하고 동일 순서의 응답을 기다린다. |
| `wmain` | wide-char CLI 인자를 파싱하고 시나리오별 실행 함수를 호출한다. |
| `main` | narrow-char 진입점이 필요한 빌드 환경에서 `wmain` 흐름으로 연결한다. |

`RunReserveOnlyScenario`와 `RunDropAckScenario`는 정상 사용 흐름이 아니라 서버의 timeout/retransmission 처리를 검증하기 위한 부정 시나리오다. `RunDisconnectScenario`와 `RunStopScenario`는 종료 경로 안정성을 검증하기 위한 별도 시나리오다.

### IntegrationTest 헬퍼

`MultiSocketRUDP/IntegrationTest/IntegrationTest.cpp`의 테스트 fixture와 헬퍼다.

| 함수 | 역할 |
|------|------|
| `GetRootRelativePath` | 테스트 실행 파일 기준으로 저장소 상대 경로를 만든다. |
| `GetTestOptionPath` | `IntegrationTest` 하위 테스트 옵션 파일 경로를 만든다. |
| `GetTestCertificatePath` | `TestCert.pfx` 경로를 반환한다. |
| `AcquireAvailableTcpPort` | 임시 SessionBroker용 TCP 포트를 확보한다. |
| `HasTestCertificateFile` | 통합 테스트용 PFX 인증서 존재 여부를 확인한다. |
| `CreateTestOptionFiles` | 테스트별 임시 SessionBroker/Client 옵션 파일을 생성한다. |
| `SetUpTestSuite` | Winsock을 초기화한다. |
| `TearDownTestSuite` | Winsock을 정리한다. |
| `SetUp` | 테스트 PFX 존재 확인, 통계 초기화, 임시 옵션 파일과 테스트 서버 준비를 수행한다. |
| `TearDown` | 테스트 서버와 임시 상태를 정리한다. |
| `RunClientScenario` | harness 프로세스를 실행하고 timeout까지 완료를 기다린다. |
| `BuildClientArgs` | harness 실행 인자에 테스트 옵션 파일 경로를 추가한다. |
| `WaitUntil` | polling 기반 조건 대기 헬퍼다. |

`CreateTestOptionFiles`는 테스트 간 포트 충돌을 줄이기 위해 실행 시점에 가용 TCP 포트를 할당받고, 파일명에도 증가 ID를 붙인다.

### TestableRUDPClient

`MultiSocketRUDP/IntegrationTest/TestableRUDPClient.*`는 테스트에서만 사용하는 `RUDPClientCore` 래퍼다.

| 함수 | 역할 |
|------|------|
| `StartClient` | 옵션 파일 경로와 CONNECT 자동 전송 여부를 받아 클라이언트를 시작한다. |
| `StopClient` | 내부 `RUDPClientCore::Stop()`을 호출한다. |
| `SetAutoReplyDataPackets` | 데이터 패킷 reply 자동 전송 여부를 바꾼다. |
| `SendPingPacket` | `Ping` 패킷을 전송한다. |
| `SendEchoRequestPacket` | 문자열 echo 요청 패킷을 전송한다. |
| `SendOrderedPacket` | 순서 검증용 `TestPacketReq`를 전송한다. |
| `DisconnectClient` | 클라이언트 disconnect 흐름을 시작한다. |
| `WaitForConnected` | CONNECT ACK 처리로 연결 상태가 될 때까지 기다린다. |
| `WaitForPong` | `PONG` 패킷 수신을 기다린다. |
| `WaitForEcho` | 기대 문자열과 일치하는 echo 응답을 기다린다. |
| `WaitForOrderedResponse` | 기대 order와 일치하는 `TestPacketRes` 응답을 기다린다. |

테스트 클라이언트는 `ShouldSendConnectPacketOnStart`와 `ShouldSendReplyToServer`를 재정의한다. 기본 `RUDPClientCore`는 두 hook 모두 `true`를 반환하지만, `TestableRUDPClient`는 `reserve-timeout`과 `drop-ack` 시나리오를 만들기 위해 CONNECT 전송과 데이터 패킷 reply 전송을 제어한다. 기본 hook과 테스트 override의 차이는 [[Client/RUDPClientCoreHooks]]에 따로 정리한다.

---

## 문서 생성 후보 분류

docs-bot이 감지한 후보 중 아래 항목은 실제 함수 문서 대상이 아니다.

| 항목 | 분류 |
|------|------|
| `stream` | 지역 변수 선언 오탐 |
| `sizeof` | 표현식 오탐 |
| `lock` | `std::scoped_lock` 지역 변수 오탐 |
| `RUDPSession` | 생성자 initializer 오탐 |
| `mutableCommandLine` | 지역 변수 선언 오탐 |
| `impl` | 멤버 initializer 오탐 |

`FromPfxFile`은 `TLSHelper::ServerCertificateConfig`의 실제 public factory이므로 오탐이 아니다. 별도 테스트 문서가 아니라 [[Common/TLSHelper]]의 서버 인증서 설정 항목에서 다룬다.

`StartClient`, `StopClient`, `SetAutoReplyDataPackets`, `WaitUntil`처럼 선언부와 구현부 양쪽에서 잡힌 항목은 중복 후보로 병합해야 한다.
