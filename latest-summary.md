<!-- RTT_BENCHMARK_SUMMARY_MARKER -->
## RTT Benchmark Result

Commit: `7b2cc2d55d3a`  
Server: `Release /O2`, IO worker: `NO_USE_IO_WORKER_THREAD_SLEEP_FOR_FRAME`  
Server threads: `1`  
BotTester: `Release / Optimize=true`

| Scenario | Samples × Runs | Median Avg | Median P95 | Δ P95 | Median P99 | Δ P99 | Worst Max |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Loss 0% | 1,000 × 5 | 56.558 µs | 88.400 µs | -61.68% | 125.700 µs | -50.71% | 670.700 µs |
| TX/RX Loss 10% | 1,000 × 5 | 5.838 ms | 32.389 ms | -0.27% | 63.895 ms | -1.19% | 356.110 ms |

Measured at (UTC): `2026-12-26T18:11:49.6132413+00:00`  
Commit log: * RUDP Core 함수 위임 싱글톤 제거 및 역할별 접근 권한 분리

Positive deltas mean RTT increased. The 10% scenario applies loss independently to BotTester TX and RX.
