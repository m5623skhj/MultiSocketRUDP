# MultiSocketRUDP

## 제작 기간 : 2024.10.20 ~ 진행중

1. [개요](#1-개요)
2. [구성](#2-구성)
   1. [서버](#21-서버)
   2. [클라이언트](#22-클라이언트)
   3. [공통](#23-공통)
3. [도구](#3-도구)
4. [문서](#4-문서)
5. [테스트](#5-테스트)
6. [GitHub Actions 자동화](#6-github-actions-자동화)
7. [측정](#7-측정)

---

## 1. 개요

[이전에 개발하던 RUDP 프로젝트](https://github.com/m5623skhj/RUDPServer)에서 부족한 점을 보완하기 위해 생성한 프로젝트입니다.

이전에 개발중이던 RUDP에서는 하나의 소켓이 여러 클라이언트에 대한 수신을, SendWorkerThread가 소유한 소켓에 대해서 클라이언트에 대한 송신을 담당하였는데,

이 경우 Send를 할 때, 하나의 소켓만 사용하게 되어 스레드를 효율적으로 사용하지 못하게 되고, 때문에 현재와 같이 클라이언트와 소켓이 1:1 대응이 되도록 수정하였습니다.

아래는 약식으로 그린 Connect, Recv, Send의 흐름도 입니다.

<img width="1063" height="541" alt="image" src="https://github.com/user-attachments/assets/b1f2dc47-24a7-4221-bb8a-8d871cc74003" />

<img width="964" height="331" alt="image" src="https://github.com/user-attachments/assets/3985f92b-019a-4b63-982d-ccd704f6fe9a" />

<img width="814" height="422" alt="image" src="https://github.com/user-attachments/assets/9697a196-4806-466e-abf5-dd0443bdab4e" />

---

## 2. 구성

솔루션에 포함된 주요 프로젝트는 아래와 같습니다.

| 프로젝트 | 설명 |
| :--- | :--- |
| `MultiSocketRUDPServer` | RUDP 서버 코어 라이브러리입니다. 세션 관리, UDP/RIO 기반 송수신, 재전송, 하트비트 처리를 담당합니다. |
| `MultiSocketRUDPClient` | RUDP 클라이언트 코어 라이브러리입니다. 서버 연결, 패킷 송수신, 응답 대기 및 재전송 처리를 담당합니다. |
| `ContentsServer` | 서버 코어를 사용하는 예제 서버 프로젝트입니다. |
| `ContentsClient` | 클라이언트 코어를 사용하는 예제 클라이언트 프로젝트입니다. |
| `Logger` | 서버, 클라이언트, 테스트 프로젝트에서 사용하는 공통 로그 출력 기능을 제공합니다. |
| `CoreTest` | 서버/클라이언트 코어의 주요 로직의 계약을 검증하는 테스트 프로젝트입니다. |
| `IntegrationTest` | 실제 서버-클라이언트 흐름을 기준으로 연결, 요청/응답, 재전송 동작을 검증하는 통합 테스트 프로젝트입니다. |
| `IntegrationClientHarness` | 통합 테스트에서 클라이언트 동작을 별도 실행 대상으로 분리하기 위한 테스트 하네스입니다. |
| `MultiSocketRUDPBotTester` | WPF 기반 행동 그래프 편집기와 C# RUDP 부하 테스트 클라이언트입니다. |
| `MultiSocketRUDPBotTester.RttBenchmark` | 단일·다중 클라이언트 및 채널별 RTT를 수집하는 콘솔 측정 도구다. |
| `MultiSocketRUDPBotTester.UnitTests` | BotTester 저장소, 암호화, 그래프, 실행 정책을 검증하는 xUnit 프로젝트입니다. |
| `ProtocolInteropTest` | C++/C# AES-GCM 패킷 형식이 공용 vector와 일치하는지 검증하는 실행형 테스트입니다. |

---

### 2.1 서버

* `MultiSocketRUDPCore`
  * UDP와 RIO를 사용하는 서버 코어입니다.
  * 스레드는 아래와 같이 구성됩니다.
    * `IO_WORKER_THREAD` : RIO 완료 큐를 처리합니다.
    * `RECV_LOGIC_WORKER_THREAD` : 클라이언트에게 받은 패킷을 바탕으로 연결, 연결 해제, 패킷 핸들러 호출 등을 담당합니다.
    * `SessionBrokerThread` : 클라이언트가 어떤 소켓과 통신할 것인지 알 수 있도록 지원하는 스레드입니다.
    * `RETRANSMISSION_THREAD` : 패킷 유실 등으로 인한 타임 아웃이 발생했을 때, 해당 패킷을 재전송해주는 스레드입니다.
      * 일정 횟수 재전송을 해보고, 응답이 오지 않을 경우, 클라이언트가 끊겼다고 판단하고, 해당 세션을 `SESSION_RELEASE_THREAD`에서 정리할 수 있도록 전달합니다.
    * `SESSION_RELEASE_THREAD` : 세션 정리를 전담하는 스레드입니다.
      * 단일 스레드입니다.
    * `HEARTBEAT_THREAD` : 각 세션의 통신 상태를 확인하기 위하여 일정 시간마다 하트비트 패킷을 보내고, 연결되지 않은 예약 세션의 만료를 검사하는 스레드입니다.
      * 단일 스레드입니다.
  
* `RUDPSession`
  * Core에서 관리되고 있는 각 세션의 정보를 담고 있는 객체입니다.
  * 하나의 UDP 소켓을 가지고 있으며, 1개의 클라이언트를 연결하는 것 같이 표현합니다.
  * 서버가 초기화 될 때, 유저가 지정한 개수로 생성됩니다.
  * 컨텐츠에서는 이 클래스를 상속 받아서 유저를 구현합니다.
  
* `RUDPSessionBroker`
  * 최초로 클라이언트와 연결하여, 유저에게 실제로 연결될 세션을 알려주는 역할을 담당합니다.
  * 세션 브로커의 경우, 클라이언트와 TCP로 연결됩니다.
  * 유저가 접속하면, 아래의 행동을 진행합니다.
    * 1. 클라이언트와 TLS로 통신하기 위한 핸드셰이크를 진행
    * 2. 클라이언트가 보낸 RUDP 프로토콜 버전 `2`를 검증
    * 3. 세션 브로커는 연결할 세션 정보와 세션 키, 세션 솔트를 클라이언트에게 발급
    * 4. 대상이 된 세션을 예약 처리한 후 연결을 종료
    * 5. 3에서 얻은 정보로 클라이언트가 패킷을 송신하면, 서버에서는 예약된 클라이언트인지를 확인하고 RUDPSession을 해당 클라이언트의 주소에 귀속

* `Ticker`와 `TimerEvent`
  * 일정 시간 마다 등록한 이벤트를 호출하는 객체입니다.
  * Ticker는 싱글턴 객체이며, Ticker에 TimerEvent를 등록하여 사용합니다.
  * Ticker는 스레드를 하나 생성하고, 이 스레드를 사용하여 TimerEvent의 시간을 확인하고 함수를 호출합니다.
  * TimerEvent를 사용할 경우, 반드시 TimerEventCreator::Create()를 통해 생성해야 하며, Ticker::RegisterTimerEvent()를 통해 Ticker에 등록해야 정상 동작합니다.

---

### 2.2 클라이언트

* `RUDPClientCore`
	* UDP를 이용한 클라이언트 코어입니다.
	* 스레드는 아래와 같이 구성됩니다.
		* `RecvThread` : 서버로 부터 수신 받은 패킷을 처리하는 단일 스레드입니다.
			* 수신 받은 패킷의 타입에 따라 분기하며, 일반 수신 패킷의 경우, 큐에 받아온 패킷들을 홀딩하고 있게 됩니다.
			* 클라이언트에서는 해당 큐에 쌓여있는 패킷들을 순서대로 꺼내어 처리해야 합니다.
		* `SendThread` : 서버로의 패킷 송신을 담당하는 단일 스레드입니다. 
		* `RetransmissionThread` : 재전송 제어를 담당하는 단일 스레드입니다.
			* 일정 횟수 이상 재전송 해보고, 서버로 부터의 응답이 여전히 없을 경우, 서버와의 연결이 끊어졌다고 판단합니다.
     			* 위의 상황 등으로 인하여 연결이 끊어졌다고 판단될 경우, 클라이언트의 모든 스레드가 정리되며, Stop 상태가 됩니다.

* `SessionGetter`
	* 클라이언트를 시작하면, 옵션 파일에 지정된 주소에 요청하여 연결할 주소 및 세션 정보를 얻어오는 클래스 입니다.
		* 위의 정보는 서버의 세션 브로커에게 얻어오며, 서버에서 얻지 못할 경우, 클라이언트가 정상적으로 가동하지 않습니다.

---

### 2.3 공통

* `Logger`
	* 로그 출력을 위한 오브젝트입니다.
		* 기본적으로 지정된 폴더에 로그 파일을 생성하며, 유저의 지정에 따라 콘솔에도 로그를 출력합니다.
		* 샘플로 들어 있는 서버나 클라이언트에 있는 LogExtension.h 파일을 참고하여 LogBase 클래스를 상속 받고 로그 클래스를 작성해주시면 됩니다.
			* 로그는 json 형식으로 출력됩니다.

* 패킷 구성
  * 위에서 부터 아래로 순차적으로 패킷 배열에 해당 내용이 들어가 있습니다.
    * `Packet header` 5byte
    * `Packet type` 1byte
    * `Packet sequence` 8byte
    * `Packet id` 4byte (`SEND_TYPE`, `UNRELIABLE_SEND_TYPE` 콘텐츠 패킷에만 존재하며 코어 패킷에는 없음)
    * `Packet body` nbyte
    * `Auth tag` 16byte

---

## 3. 도구
   1. PacketGenerator
      * PacketGenerate.bat 파일을 실행하면 PacketDefine.yml 파일을 참조하여 아래 파일들을 생성 혹은 수정합니다.
        * PlayerPacketHandler.cpp
        * Player.h의 패킷 핸들러 부문
        * PlayerPacketHandlerRegister.cpp
        * PlayerPacketHandlerRegister.h
        * Protocol.cpp
        * Protocol.h
        * PacketIdType.h
      * 각 파일 생성 경로를 Tool/PacketGenerator/PacketItemsFilePath.py에 정의하면 해당 경로에 생성됩니다.
      * YAML 구문이나 타입 검증에 실패하면 기존 생성 파일을 수정하지 않습니다. `Packet:` 또는 `Structs:` 목록을 명시적으로 비운 유효한 스키마는 해당 생성 영역을 비우는 정의로 처리됩니다.
      * 해당하는 파일이 없을 경우 새로 생성합니다.
      * 각 파일들의 diff를 확인해 보고, 패킷 제네레이트의 결과물 파일이 이전 각 파일들의 원본과 비교하여 수정 사항이 없을 경우, 파일을 수정하지 않습니다.
        * 필요 없는 빌드 횟수를 줄이기 위하여 위와 같은 동작을 채택함
      * `Structs`에 함수 없는 사용자 정의 데이터 구조체를 선언하고 패킷 필드에서 사용할 수 있습니다.
      * 패킷과 구조체 필드에는 `vector`, `list`, `set`, `map`, `unordered_set`, `unordered_map` 및 이들의 중첩 타입을 사용할 수 있습니다.
      * `unordered_set`과 `unordered_map`은 데이터만 복원하며 삽입 순서, 순회 순서, bucket 배치를 보존하지 않습니다.
      * BotTester의 `Generated/*.g.cs`, 실제 핸들러 연결과 생성 바이트 테스트도 함께 갱신한다.
      * 자세한 YAML 문법과 지원 제한은 [PacketGenerator](./Docs/Tools/PacketGenerator.md), wire 형식은 [NetBuffer 컨테이너 직렬화](./Docs/Server/ContainerSerialization.md)를 참고합니다.
   2. RunDebug
      * 간단하게 디버그 모드의 Contents Client와 Contents Server(테스트 용 프로젝트)를 구동하기 위해 제공되는 배치 파일입니다.
   3. 개발용 인증서
      * 테스트용 인증서를 생성 및 삭제합니다.
      * CreateDevTLSCert.bat
        * 테스트용 TLS 인증서를 제작하는 배치파일입니다.
        * `DevServerCert` 라는 이름의 인증서를 제작합니다.
      * RemoveDevTLSCert.bat
        * `DevServerCert` 라는 이름을 가진 인증서를 제거합니다.
      * CreateDevTLSPfx.bat
        * 통합 테스트용 `TestCert.pfx`와 `TestCert.cer`를 `MultiSocketRUDP/IntegrationTest`에 생성합니다. `127.0.0.1`을 SAN에 포함하며 [로컬 신뢰 조건](./Docs/Common/TLSHelper.md#개발테스트-인증서)과 [CI의 임시 등록 절차](./Docs/Testing/CI.md#통합-테스트-인증서)가 다릅니다.
   4. 테스트 실행
      * `BuildCoreTestAndRunUnitTest.bat` : CoreTest를 Debug x64로 빌드하고 실행합니다.
      * `BuildIntegrationTestAndRun.bat` : 필요한 PFX를 생성한 뒤 IntegrationTest를 빌드하고 실행합니다.
   5. 패킷 정의 업로드
      * `PacketUploader.bat` : `PacketDefine.yml`을 설정된 Google Sheets worksheet에 업로드합니다.
      * `PacketGenerateAndUploader.bat` : 패킷 코드를 생성한 뒤 업로드를 연속 실행합니다.
      * 자세한 주의점은 [PacketUploader](./Docs/Tools/PacketUploader.md)를 참고합니다.
   6. 로그 압축
      * `LogCompress.bat` : 스크립트 위치 아래 `Log Folder`의 `.txt` 로그를 검증된 `.tar.gz`로 압축합니다.
      * 자세한 경로와 보존 정책은 [개발·테스트 보조 스크립트](./Docs/Tools/DevelopmentScripts.md)를 참고합니다.

---

## 4. 문서

처음 보는 경우 [문서 읽기 가이드](./Docs/ReadingGuide.md)에서 역할과 목적에 맞는 순서를 선택합니다. 전체 목록은 [Docs](./Docs/README.md)에서 확인한다. [문서 대조 기록](./Docs/DocumentationAudit.md)에는 검토 범위와 구현상 제한을 정리한다.

---

## 5. 테스트

* `CoreTest`는 GoogleTest 기반 유닛 테스트입니다.
* `IntegrationTest`는 실제 서버/클라이언트, TLS, UDP 흐름을 사용하는 통합 테스트입니다.
* `MultiSocketRUDPBotTester.UnitTests`는 xUnit 기반 BotTester 유닛 테스트입니다.
* `ProtocolInteropTest`는 10개의 공용 vector로 신뢰성·비신뢰성 방향을 포함한 C++/C# 패킷 암호화 호환성을 검증합니다.
* PR CI는 변경 경로에 따라 Native GTest, BotTester xUnit/프로토콜 테스트와 workflow actionlint를 선택적으로 실행하고, `build-and-test` 체크로 결과를 집계합니다.
* 자세한 실행 방법과 CI 주의점은 [Testing](./Docs/Testing.md)을 참고합니다.

---

## 6. GitHub Actions 자동화

GitHub Actions는 PR 병합을 검증하는 CI와 코드 리뷰, 문서 유지보수, 정적 분석을 지원하는 자동화로 구성됩니다.

| 구분 | Action | 실행 조건 | 역할 |
| :--- | :--- | :--- | :--- |
| PR CI | [PR CI](./.github/workflows/CI.yml) | PR 생성, 갱신, 재오픈 | 변경 경로를 분류해 필요한 테스트와 workflow actionlint를 실행한 뒤 `build-and-test` 필수 체크로 결과를 집계합니다. 같은 PR의 이전 실행은 새 commit이 올라오면 취소합니다. |
| PR CI | [Native GTest](./.github/workflows/GoogleTest.yml) | PR CI에서 C++ 관련 변경 시 호출 | C++ Debug x64 빌드, GoogleTest 유닛·통합 테스트, 실패 테스트 재시도와 커버리지 측정을 수행합니다. |
| PR CI | [BotTester Protocol Interop](./.github/workflows/BotTester.yml) | PR CI에서 BotTester 관련 변경 시 호출 | .NET 9 빌드, xUnit 테스트와 C# protocol vector 검증을 수행합니다. 공용 vector 변경 시에는 PR CI가 Native GTest도 함께 호출합니다. |
| 성능 추세 | [RTT Benchmark](./.github/workflows/RttBenchmark.yml) | 관련 PR, `main` 병합, 수동 실행 | 서버와 BotTester를 Release 최적화로 빌드해 유실률 0%·10% RTT와 신뢰성·비신뢰성 혼합 채널 RTT/응답률을 측정합니다. `main` 측정만 공식 이력과 그래프에 자동 반영합니다. |
| 메모리 검사 | [AddressSanitizer](./.github/workflows/AddressSanitizer.yml) | 매일 04:30 KST, 수동 실행 | 일반 빌드와 분리해 ASan 검출 확인과 CoreTest를 수행한다. |
| 안정성 | [Native Stability](./.github/workflows/Stability.yml) | 매일 03:30 KST, 수동 실행 | 동시 송수신·연결 해제·세션 풀 재사용 통합 테스트를 독립 프로세스로 반복하고 최초 실패 자료를 보존합니다. |
| 리뷰 보조 | [Gemini PR Comment Bot](./.github/workflows/GeminiPRCommoentBot.yml) | PR 생성, 갱신, 재오픈 | 코드 diff를 분석해 AI 리뷰 주석을 남깁니다. 병합 필수 체크로 사용하지 않습니다. |
| 문서 자동화 | [docs-bot](./.github/workflows/docs-bot.yml) | 매일, `docs-review` 라벨, 수동 실행 | 병합된 코드의 인터페이스 변경을 분석해 문서 최신화 PR을 제안합니다. |
| 품질 분석 | [Daily Static Analysis](./.github/workflows/StaticAnalysis.yml) | 매일 09:30 KST, 수동 실행 | C++ MSVC Native Analysis와 .NET Roslyn Analysis를 수행하고 분석 로그를 artifact로 보관합니다. |

PR CI의 변경 경로 분류, 테스트 과정과 필수 체크 구성은 [Testing](./Docs/Testing.md), 문서 자동화의 상세 동작은 [docs-bot](./Scripts/DocsBot/README.md)을 참고합니다.

---

## 7. 측정

* [RTT 측정](https://github.com/m5623skhj/MultiSocketRUDP/issues/185#issuecomment-4670917398)
* [손실률 수반 RTT 측정](https://github.com/m5623skhj/MultiSocketRUDP/issues/206#issuecomment-5213531330)
* [1,000 클라이언트 처리량 및 RTT 비교 측정](https://github.com/m5623skhj/MultiSocketRUDP/issues/228#issuecomment-5460688159)

아래 그래프는 `main`의 공식 측정에서 반복 실행의 중앙값을 보여줍니다. Ping/Pong 그래프는 최근 10회의 날짜(UTC)·커밋 로그·P95/P99 RTT(ms)를 표시하고, 채널 비교 그래프는 조건이 맞는 최근 10쌍의 커밋·양쪽 RTT·응답률을 표시합니다.

> 자동 측정은 workflow가 지정한 `windows-latest` 실행기에서 수행한다. CPU·메모리·이미지 등 실제 환경은 해당 실행의 기록을 기준으로 확인한다. 실제 CPU 모델과 runner 이미지는 실행 시점에 따라 달라질 수 있으므로, 결과는 특정 PC의 절대 성능보다 동일한 CI 조건에서의 커밋 간 RTT 변화 추세를 비교하는 용도로 해석해야 합니다.

### 패킷 유실률 0%

![최근 10회 RTT P95/P99 추세 - 유실률 0%](https://raw.githubusercontent.com/m5623skhj/MultiSocketRUDP/benchmark-data/rtt-loss-0.svg)

### BotTester 송신·수신 유실률 각각 10%

![최근 10회 RTT P95/P99 추세 - 송수신 유실률 10%](https://raw.githubusercontent.com/m5623skhj/MultiSocketRUDP/benchmark-data/rtt-loss-10.svg)

### 동일한 순차 방식의 신뢰성·비신뢰성 채널 RTT·응답률

최신 결과와 기록된 측정 조건이 같은 최근 10회 공식 측정을 표시합니다. 비교·혼합 채널 그래프의 RTT 축·툴팁·하단 표와 채널 측정 요약은 µs 단위로 표시하며, 원본 JSON은 ms 단위를 유지합니다. 비교 그래프는 반복 실행의 P95/P99 RTT 중앙값과 양쪽 응답률을 함께 보여줍니다. 응답률은 송신 시도 대비 제한 시간 내 응답 비율입니다. 유실된 요청은 RTT 계산에서 제외되므로, RTT 감소와 함께 응답률도 확인해야 합니다. 응답이 없는 RTT는 `N/A`로 표시합니다.

각 채널의 단독 측정은 같은 9바이트 Echo 본문으로 한 건의 응답을 받은 즉시 다음 요청을 보냅니다. 고정 송신 간격 없이 워밍업 100건·본 측정 1,000건·3회 실행하며, 비신뢰 요청은 1초 타임아웃 시 미수신으로 집계하고 다음 요청을 보냅니다. 송신 큐 대기를 포함하며, 동일 커밋과 조건의 측정 버전 3 결과만 비교합니다. 기존 Ping/Pong 및 버전 1·2 결과와 추세선을 연결하지 않습니다.

신뢰 요청의 타임아웃은 측정 실패로 처리합니다. 같은 순차 요청 방식이라도 RTT와 유실률에 따라 실제 초당 요청 수는 달라지므로, 이 결과는 고정 부하나 최대 처리량 비교를 뜻하지 않습니다. 새 그래프는 버전 3 결과가 공식 이력에 기록된 뒤부터 채워집니다.

![순차 방식의 신뢰성·비신뢰성 RTT 및 응답률 비교](https://raw.githubusercontent.com/m5623skhj/MultiSocketRUDP/benchmark-data/channel-comparison.svg)

신뢰성·비신뢰성 혼합 전송 중 비신뢰성 채널:

![혼합 전송의 비신뢰성 RTT 및 응답률 추이](https://raw.githubusercontent.com/m5623skhj/MultiSocketRUDP/benchmark-data/channel-mixed.svg)

[최근 RTT 측정 표](https://github.com/m5623skhj/MultiSocketRUDP/tree/benchmark-data#recent-measurements) · [전체 RTT 이력 JSON](https://raw.githubusercontent.com/m5623skhj/MultiSocketRUDP/benchmark-data/rtt-history.json) · [채널 측정 요약](https://github.com/m5623skhj/MultiSocketRUDP/blob/benchmark-data/channel-summary.md) · [채널 이력 JSON](https://raw.githubusercontent.com/m5623skhj/MultiSocketRUDP/benchmark-data/channel-history.json) · [벤치마크 자동화 상세](./Scripts/RTTBenchmark/README.md)

---
