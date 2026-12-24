<!-- RTT_BENCHMARK_SUMMARY_MARKER -->
## RTT Benchmark Result

Commit: `d0649a95a075`  
Server: `Release /O2`, IO worker: `NO_USE_IO_WORKER_THREAD_SLEEP_FOR_FRAME`  
Server threads: `1`  
BotTester: `Release / Optimize=true`

| Scenario | Samples × Runs | Median Avg | Median P95 | Δ P95 | Median P99 | Δ P99 | Worst Max |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Loss 0% | 1,000 × 5 | 188.746 µs | 236.200 µs | +261.72% | 259.400 µs | +210.29% | 1.543 ms |
| TX/RX Loss 10% | 1,000 × 5 | 5.862 ms | 32.392 ms | -0.58% | 64.587 ms | +1.68% | 297.759 ms |

Measured at (UTC): `2026-12-24T16:34:11.0951624+00:00`  
Commit log: * TLS 브로커의 누적 협상 제한에 맞춰 통합 테스트 대기 시간 수정

Positive deltas mean RTT increased. The 10% scenario applies loss independently to BotTester TX and RX.
