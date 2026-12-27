<!-- RTT_BENCHMARK_SUMMARY_MARKER -->
## RTT Benchmark Result

Commit: `d67828c53dc5`  
Server: `Release /O2`, IO worker: `NO_USE_IO_WORKER_THREAD_SLEEP_FOR_FRAME`  
Server threads: `1`  
BotTester: `Release / Optimize=true`

| Scenario | Samples × Runs | Median Avg | Median P95 | Δ P95 | Median P99 | Δ P99 | Worst Max |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Loss 0% | 1,000 × 5 | 137.263 µs | 183.300 µs | +107.35% | 210.500 µs | +67.46% | 1.657 ms |
| TX/RX Loss 10% | 1,000 × 5 | 6.478 ms | 32.652 ms | +0.81% | 79.390 ms | +24.25% | 265.634 ms |

Measured at (UTC): `2026-12-27T06:52:36.7291006+00:00`  
Commit log: * RUDP 세션 접근 권한을 역할별로 분리하고 Delegate를 Access로 전환

Positive deltas mean RTT increased. The 10% scenario applies loss independently to BotTester TX and RX.
