<!-- RTT_BENCHMARK_SUMMARY_MARKER -->
## RTT Benchmark Result

Commit: `4d15a51fb43c`  
Server: `Release /O2`, IO worker: `NO_USE_IO_WORKER_THREAD_SLEEP_FOR_FRAME`  
Server threads: `1`  
BotTester: `Release / Optimize=true`

| Scenario | Samples × Runs | Median Avg | Median P95 | Δ P95 | Median P99 | Δ P99 | Worst Max |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Loss 0% | 1,000 × 5 | 123.175 µs | 145.300 µs | -38.48% | 161.900 µs | -37.59% | 1.467 ms |
| TX/RX Loss 10% | 1,000 × 5 | 6.226 ms | 32.408 ms | +0.05% | 66.992 ms | +3.72% | 197.355 ms |

Measured at (UTC): `2026-12-24T16:46:33.4361909+00:00`  
Commit log: * 동일한 Runner에서 PR 기준 커밋과 변경 커밋의 RTT 비교

Positive deltas mean RTT increased. The 10% scenario applies loss independently to BotTester TX and RX.
