# CI 가이드

> 변경 경로에 따라 실행되는 검사, PR 필수 체크, RTT 성능 이력 자동화의 운영 기준을 정리한다.

## 목차

1. [workflow 구성](#workflow-구성)
2. [변경 경로별 실행 범위](#변경-경로별-실행-범위)
3. [RTT 성능 벤치마크](#rtt-성능-벤치마크)
4. [통합 테스트 인증서](#통합-테스트-인증서)
5. [필수 체크](#필수-체크)
6. [실패 조사 순서](#실패-조사-순서)
7. [더 자세히 보기](#더-자세히-보기)

---

## workflow 구성

| 파일 | 역할 |
|---|---|
| `.github/workflows/CI.yml` | 변경 경로 분류, workflow actionlint와 최종 상태 집계 |
| `.github/workflows/GoogleTest.yml` | C++ build, CoreTest, IntegrationTest, coverage |
| `.github/workflows/BotTester.yml` | .NET build, xUnit, C# protocol vector 검증 |
| `.github/workflows/RttBenchmark.yml` | Release RTT 측정, PR 결과 비교, `main` 공식 이력 갱신 |
| `.github/workflows/docs-bot.yml` | 문서 변경 후보 자동화 |
| `.github/workflows/GeminiPRCommoentBot.yml` | 보조 AI 리뷰 status |
| `.github/workflows/StaticAnalysis.yml` | 매일·수동 MSVC 네이티브 및 .NET Roslyn 정적 분석 |
| `.github/workflows/Stability.yml` | 매일 03:30 KST·수동 멀티스레드 통합 테스트 반복, 최초 실패 보존 |
| `.github/workflows/AddressSanitizer.yml` | 매일 04:30 KST·수동 ASan 계측 CoreTest 및 검출 확인 |

ASan 검사는 PR 필수 체크와 별도로 실행한다. 일반 빌드와 분리된 Debug x64 산출물에서
메모리 오류 검출을 확인한 뒤 CoreTest를 실행하며 오류를 재시도로 숨기지 않는다.
실행 방법과 검출 범위는 [ASan 검사 가이드](../../Scripts/ASan/README.md)를 참고한다.

멀티스레드 반복 검사는 PR 필수 체크와 별도로 실행한다. 동시 송수신·연결 해제·세션 재사용과
종료 시나리오를 케이스별 독립 프로세스로 5회 반복하며, 최초 실패에서 중단한다.
실행 방법과 결과 해석은 [안정성 검사 가이드](../../Scripts/Stability/README.md)를 참고한다.

---

## 변경 경로별 실행 범위

| 변경 경로 | Native GTest | BotTester | actionlint | RTT Benchmark |
|---|---:|---:|---:|---:|
| C++ 네트워크·공통·콘텐츠 서버 코드, submodule | 실행 | 실행 | 미실행 | 경로별 실행 |
| 그 밖의 `MultiSocketRUDP/**`, C++ 테스트 | 실행 | 미실행 | 미실행 | 경로별 실행 |
| BotTester 프로토콜·버퍼·세션·패킷 생성 결과 | 실행 | 실행 | 미실행 | 실행 |
| 그 밖의 `MultiSocketRUDPBotTester/**` | 미실행 | 실행 | 미실행 | 실행 |
| 패킷 YAML·생성기·생성 배치 파일 | 실행 | 실행 | 미실행 | 실행 |
| 공용 `ProtocolInteropV2Vector.json` | 실행 | 실행 | 미실행 | 실행 |
| `Scripts/RTTBenchmark/**` | 미실행 | 미실행 | 미실행 | 실행 |
| `.github/workflows/CI.yml` | 실행 | 실행 | 실행 | 미실행 |
| 그 밖의 `.github/workflows/**` | 경로별 선택 | 경로별 선택 | 실행 | workflow별 선택 |
| 아래 경로에 해당하지 않는 문서만 변경 | 미실행 | 미실행 | 미실행 | 미실행 |

프로토콜 경로 변경 시 `Protocol generated code sync`도 실행하여 생성기 회귀 테스트와 `--check`를 수행한다.
생성 결과가 오래됐거나 양쪽 검사 중 하나라도 실패하면 `build-and-test`가 실패한다.
기존 네트워크·콘텐츠 구현은 보수적으로 포함하며 정확한 목록은 `CI.yml`의 `protocol` 필터가 기준이다.
사용 방법은 [패킷 생성기](../Tools/PacketGenerator.md)를 참고한다.

문서도 경로로 분류한다. 예를 들어 `MultiSocketRUDPBotTester/README.md`는 BotTester 분류에, `Scripts/RTTBenchmark/README.md`는 RTT 분류에 포함된다. 문서 확장자만으로 자동 제외하지 않는다.

경로 분류 결과는 테스트 면제를 뜻하지 않는다. 문서만 바뀌었더라도 문서가 설명하는 동작과 현재 코드가 일치하는지는 reviewer가 확인한다.

PR CI는 PR 번호를 concurrency group으로 사용한다. 같은 PR에 새 commit이 올라오면 이전 실행을 취소하고 최신 commit만 계속 검증한다. `.github/workflows/**`가 변경되면 SHA-256을 확인한 고정 버전의 actionlint로 전체 workflow를 검사하며, 결과는 `build-and-test`에 포함된다.

---

## RTT 성능 벤치마크

`RttBenchmark.yml`은 `ContentsServer`와 전용 BotTester 콘솔 클라이언트를 서로 다른 프로세스로 실행해 루프백 Ping/Pong RTT와 신뢰성·비신뢰성 채널의 RTT·응답률을 측정한다. 기능 정합성을 판정하는 기존 CI와 달리, 수정 전후의 지연 시간과 전달률 추세를 관찰하기 위한 정보성 workflow다.

### 이벤트별 동작

| 이벤트 | 측정·표시 | 공식 이력 갱신 |
|---|---|---:|
| 관련 경로를 변경한 PR | Job Summary, PR 코멘트, 30일 artifact | 안 함 |
| `main` push | Job Summary, 30일 artifact | `benchmark-data` 브랜치에 자동 반영 |
| 수동 `workflow_dispatch` | Job Summary, 30일 artifact | 안 함 |
| `benchmark-data` push | workflow를 실행하지 않음 | 해당 없음 |

PR 이벤트의 base SHA(일반적으로 `main`)와 head SHA를 각각 체크아웃하고 같은 Windows runner에서 기준 빌드 → PR 빌드 → 기준 측정 → PR 측정 → 비교 순으로 진행한다. 두 커밋의 서버와 클라이언트는 각각 별도 경로에 빌드한다. `main`에 병합된 뒤에는 해당 commit을 다시 측정하고 성공한 결과를 `rtt-history.json`에 기록한다. 같은 commit을 다시 측정하면 기존 결과를 교체한다.

### 고정 측정 조건

| 항목 | 설정 |
|---|---|
| 서버 | MSVC x64 Release, `/O2` |
| IO worker | `RUDP_RTT_BENCHMARK_BUILD`로 `NO_USE_IO_WORKER_THREAD_SLEEP_FOR_FRAME` 강제 |
| 서버 thread | 측정 중에만 `THREAD_COUNT=1`로 변경하고 종료 시 원본 설정 복원 |
| BotTester | .NET 9 Release, `Optimize=true` |
| 유실률 0% | 워밍업 500회, 1,000회 × 5 runs |
| 유실률 10% | 워밍업 100회, 1,000회 × 5 runs |
| 유실 모델 | BotTester 송신과 수신에 각각 독립적으로 10% 적용 |
| 채널 비교 | 단독은 응답 직후 다음 1건, 비신뢰 유실은 요청별 타임아웃 후 진행. 혼합은 10ms마다 비신뢰 10건·신뢰 1건 |
| 채널 표본 | 단독은 각 채널 워밍업 100건·본 측정 1,000건 × 3 runs. 혼합은 run당 비신뢰 1,000건·신뢰 100건, 응답 timeout 1초 |
| 대표값 | 각 run 통계의 중앙값 |
| 실행 제한 | Ping/Pong은 warmup과 각 run 각각 300초. 채널은 각 run의 연결·워밍업·본 측정 합계 60초. 측정 job은 PR 90분, 그 외 45분 |

0%·10%와 세 채널 시나리오는 같은 runner에서 순차 실행한다. 병렬 측정은 CPU 경합으로 RTT를 왜곡하고 singleton BotTester 상태를 공유할 수 있으므로 사용하지 않는다.
Ping/Pong은 각 warmup/run의 시작과 완료, P95/P99, 경과 시간, 초당 처리량을 콘솔에 출력하며 각 실행은 300초로 제한한다. 채널은 run별 경과 시간과 결과를 `channel-*.json`에 기록한다. 단독 측정에서 비신뢰 요청은 1초 타임아웃 후 다음 요청으로 진행하고, 신뢰 요청은 타임아웃 시 측정을 실패 처리한다. 비신뢰 요청도 run 전체의 60초 제한은 적용받는다.

### 이력과 그래프 해석

- `benchmark-data/rtt-history.json`은 commit별 전체 공식 이력을 보존한다.
- `rtt-loss-0.svg`와 `rtt-loss-10.svg`는 최근 10개 공식 측정의 P95/P99를 표시한다.
- `channel-unreliable-only.svg`와 `channel-mixed.svg`는 조건이 같은 최근 공식 측정의 비신뢰성 P95/P99와 응답률을 표시한다.
- `channel-comparison.svg`는 같은 커밋·조건의 버전 3 단독 측정만 짝지어 신뢰·비신뢰 P95/P99와 응답률을 표시한다. 양쪽 모두 응답 직후 다음 요청을 보내며, 비신뢰 유실은 1초 타임아웃 후 진행한다. 워밍업 100건·본 측정 1,000건·3회 실행이며, 기존 Ping/Pong 및 버전 1·2 추세와 분리한다.
- `channel-history.json`은 최근 150개 채널 시나리오 결과를 보존한다.
- 채널 SVG의 RTT 축·툴팁·하단 표와 채널 요약의 RTT는 µs로 표시한다. JSON의 `p50Ms`·`p95Ms`·`p99Ms`는 ms를 유지하고 표시할 때만 변환한다. 응답률·변화율은 %를 유지한다.
- `rtt-loss-0.svg`와 `rtt-loss-10.svg`의 변화율은 현재 값과 이전 최대 5개 측정 중앙값을 비교한 백분율이다.
- `channel-unreliable-only.svg`와 `channel-mixed.svg`의 변화율은 같은 commit을 제외한 직전 호환 측정값과 비교한 백분율이다. 이전 5개 중앙값을 사용하지 않는다. `channel-comparison.svg`는 변화율 대신 양쪽 RTT와 응답률을 표시한다. RTT 변화율이 양수면 지연이 증가한 것이다.
- PR 코멘트와 Job Summary의 변화율은 같은 job에서 측정한 기준 커밋 대비 값이다. `main` push와 수동 실행은 이전 공식 측정과 비교한다.
- `Max`는 hosted runner의 OS 스케줄링 노이즈에 민감하므로 표의 참고값으로만 남기고 추세 그래프에는 사용하지 않는다.
- 저장소 `README.md`는 `benchmark-data` 브랜치의 raw SVG를 표시하므로 공식 이력이 갱신되면 별도 README commit 없이 그래프도 바뀐다.

GitHub-hosted runner는 전용 성능 장비가 아니므로 한 번의 상승만으로 회귀를 확정하지 않는다. P95/P99가 여러 commit에서 같은 방향으로 움직이는지 확인하고, 의심 commit은 수동 재실행 또는 동일 환경의 로컬 측정으로 교차 검증한다.

### 권한과 재귀 실행 방지

PR 측정 job은 저장소를 읽고 PR 코멘트를 갱신할 권한만 사용한다. `main` push 뒤의 이력 기록 job만 `contents: write`로 `benchmark-data`를 갱신한다. 이 push는 `GITHUB_TOKEN`으로 생성되고 workflow의 push 대상도 `main`으로 제한되어 있으므로 RTT workflow를 재귀 실행하지 않는다.

---

## 통합 테스트 인증서

`GoogleTest.yml`과 `Stability.yml`은 `CreateDevTLSPfx.bat`로 테스트용 PFX와 공개 인증서를 생성한다. [Add-IntegrationTestTrust.ps1](../../MultiSocketRUDP/Tool/ForTLS/Add-IntegrationTestTrust.ps1)은 GitHub Actions에서만 실행하며 등록 단계의 시간제한은 2분이다.

1. `TestCert.cer`의 지문으로 실행기의 `LocalMachine\Root` 저장소를 확인한다.
2. 새로 등록할 때만 정리 대상 지문을 단계 출력에 먼저 기록한다.
3. 테스트가 끝나면 항상 실행되는 정리 단계에서 그 지문의 인증서만 제거한다. 이미 신뢰된 인증서는 정리 대상에서 제외한다.

로컬 실행의 준비 조건은 [TLS 테스트 인증서](../Common/TLSHelper.md#개발테스트-인증서)를 참고한다.

## 필수 체크

Branch protection의 필수 체크는 `build-and-test` 하나다. 이 job은 모든 PR에서 생성되며 필요한 테스트와 actionlint가 모두 성공하면 성공하고, 관련 없는 검사의 정상 skip은 허용한다.

`RTT Benchmark`는 초기 운영 단계에서 성능 추세를 수집하는 정보성 검사이므로 `build-and-test`에 포함하지 않는다. 이후 merge gate로 승격하려면 runner 노이즈를 고려한 회귀 임계값을 먼저 합의하고 branch protection required check를 별도로 설정한다.

`Expected — Waiting for status to be reported`가 계속 보이면 repository required checks에 과거 이름이 남아 있는지 확인한다. `CI Gate`, `Native GTest`, `Native GTest / build-and-test`, `BotTester Protocol Interop` 같은 이전 항목이 아니라 `build-and-test`를 사용한다.

AI 리뷰 status `ai-review-check`는 외부 API의 rate limit과 일시 장애 영향을 받으므로 merge gate가 아닌 보조 신호로 취급한다.

---

## 실패 조사 순서

1. `build-and-test`가 요구한 하위 workflow를 확인한다.
2. build 실패와 test 실패를 분리한다.
3. test 실패면 XML과 실패 test 이름을 기준으로 로컬 단일 실행을 시도한다.
4. IntegrationTest면 인증서 신뢰·접속 이름·생성 스크립트의 한계, child process 종료, 포트·timeout 영향을 확인한다.
5. retry 성공만으로 종료하지 말고 최초 실패가 timing 의존인지 조사한다.

Native GTest 실행은 CoreTest에 10분 상한을 적용하고 전체 job은 45분으로 제한한다. IntegrationTest는 반복 서버 생성·정리 과정의 RIO 종료 상태가 다음 fixture에 영향을 주지 않도록 `--gtest_list_tests` 결과의 각 테스트를 별도 프로세스에서 실행하며, 실패 재시도도 테스트별 독립 프로세스를 유지한다. 테스트별 180초 상한을 넘기면 프로세스 트리를 종료하고 해당 테스트 이름과 제한 시간을 crash 항목 및 콘솔에 보고한다. IntegrationTest의 child process 출력은 pipe EOF를 무기한 기다리지 않고 현재 읽을 수 있는 데이터만 회수한다.

RTT workflow가 실패하면 다음 순서로 확인한다.

1. 서버가 Release x64, `/O2`, `RUDP_RTT_BENCHMARK_BUILD` 조건으로 빌드됐는지 확인한다.
2. 임시 인증서 생성과 정리, 서버 프로세스 종료, 사용 포트 충돌 여부를 확인한다.
3. `rtt-loss-0.json`과 `rtt-loss-10.json` 생성 여부를 artifact에서 확인한다.
4. `channel-unreliable-only.json`, `channel-reliable-baseline.json`, `channel-mixed.json` 생성 여부를 확인한다.
   단독 결과의 `schemaVersion=3`, 각 run의 시도 수와 응답률·`timedOut`, `channel-comparison.svg`의 측정 쌍 표시 여부도 확인한다. 기존 버전만 있거나 조건이 맞는 쌍이 없으면 비교 그래프는 대기 안내를 표시한다.
5. PR 비교가 실패하면 artifact의 `base/`와 루트에서 각각 기준 커밋과 PR의 JSON·서버 로그를 확인한다. 공식 이력은 PR 비교에 사용하지 않는다.
6. `main` 측정은 성공했지만 이력 기록이 실패하면 workflow의 `contents: write` 권한과 branch 정책을 확인한다.

---

## 더 자세히 보기

- [테스트 상세 레퍼런스 — CI 흐름](TestingReference.md#ci-흐름)
- [통합·프로토콜 테스트](IntegrationTests.md)
- [RTT Benchmark 실행·결과 상세](../../Scripts/RTTBenchmark/README.md)
- [docs-bot](../../Scripts/DocsBot/README.md)
