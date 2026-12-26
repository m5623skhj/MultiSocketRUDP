# RTT benchmark history

rtt-history.json keeps the complete official Ping/Pong history. Its charts and table render the latest 10 `main` measurements.

## Packet loss 0%

![RTT loss 0%](./rtt-loss-0.svg)

## BotTester TX/RX loss 10%

![RTT loss 10%](./rtt-loss-10.svg)

## Sequential channel RTT and response rate

Standalone v3 compares the latest 10 compatible same-commit pairs: the same 9-byte Echo, one outstanding request, and no fixed send interval. An unreliable request timeout counts as missing and permits the next request; a reliable timeout fails the measurement. Earlier versions are not joined to this trend.

Mixed v1 keeps its separate 10:1 load with a 10 ms delay per batch. Missing responses are excluded from RTT; read latency together with response rate. Channel history retains the latest 150 scenario results.

![Reliable vs unreliable, sequential Echo](./channel-comparison.svg)

![Mixed-load unreliable RTT and response rate](./channel-mixed.svg)

[Channel summary](./channel-summary.md) · [Channel history](./channel-history.json)

## Recent measurements

| Date (UTC) | Commit | Commit log | Loss 0% P95 | Loss 0% P99 | TX/RX loss 10% P95 | TX/RX loss 10% P99 |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| 2026-12-26 | `21e5384` | * RUDP 서버의 미사용 ICore 인터페이스 제거 | 0.231 ms | 0.255 ms | 32.477 ms | 64.664 ms |
| 2026-12-24 | `4d15a51` | * 동일한 Runner에서 PR 기준 커밋과 변경 커밋의 RTT 비교 | 0.145 ms | 0.162 ms | 32.408 ms | 66.992 ms |
| 2026-12-24 | `d0649a9` | * TLS 브로커의 누적 협상 제한에 맞춰 통합 테스트 대기 시간 수정 | 0.236 ms | 0.259 ms | 32.392 ms | 64.587 ms |
| 2026-11-23 | `254ebba` | * RUDP 서버·클라이언트 진단 통합 | 0.065 ms | 0.084 ms | 32.581 ms | 63.520 ms |
| 2026-11-17 | `d39f356` | * TLS·브로커 연결 단계별 진단과 오류 원인 보존 | 0.227 ms | 0.250 ms | 32.461 ms | 63.982 ms |
| 2026-11-16 | `8b65e4b` | * 서버와 클라이언트 TLS 변경 이력 통합 | 0.137 ms | 0.156 ms | 32.461 ms | 65.435 ms |
| 2026-11-15 | `3b21e76` | * 통합 클라이언트의 Windows 소켓 헤더 포함 순서 수정 | 0.213 ms | 0.242 ms | 32.449 ms | 64.507 ms |
| 2026-11-15 | `ac94f2c` | * 원격 라이브러리 변경과 진단 로그 개선 통합 | 0.236 ms | 0.308 ms | 32.494 ms | 64.719 ms |
| 2026-11-11 | `69aa11b` | * README의 비신뢰성 RTT 테스트 그래프 단위 수정 | 0.220 ms | 0.254 ms | 32.445 ms | 64.516 ms |
| 2026-11-11 | `b5fed3c` | * RTT 벤치마크 테스트를 일관성 있게 그래프가 보이도록 수정   * 비신뢰성 송신 테스트를 10회 기준에서 1회 기준으로 수정   * 비신뢰성 송신 테스트를 10ms 대기에서 수신 즉시 재송신으로 수정 | 0.212 ms | 0.273 ms | 32.665 ms | 64.601 ms |

Last updated by `21e53843fb5c6e9b18dab719c3d4c3d6ac1ab397` at 2026-12-26T14:33:45.1206941+00:00.
