<!-- RTT_BENCHMARK_SUMMARY_MARKER -->
## RTT Benchmark Result

Commit: `21e53843fb5c`  
Server: `Release /O2`, IO worker: `NO_USE_IO_WORKER_THREAD_SLEEP_FOR_FRAME`  
Server threads: `1`  
BotTester: `Release / Optimize=true`

| Scenario | Samples × Runs | Median Avg | Median P95 | Δ P95 | Median P99 | Δ P99 | Worst Max |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Loss 0% | 1,000 × 5 | 187.814 µs | 230.700 µs | +58.77% | 255.000 µs | +57.50% | 1.913 ms |
| TX/RX Loss 10% | 1,000 × 5 | 6.146 ms | 32.477 ms | +0.21% | 64.664 ms | -3.47% | 265.164 ms |

Measured at (UTC): `2026-12-26T14:33:45.1206941+00:00`  
Commit log: * RUDP 서버의 미사용 ICore 인터페이스 제거

Positive deltas mean RTT increased. The 10% scenario applies loss independently to BotTester TX and RX.
