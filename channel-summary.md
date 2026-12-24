## Channel RTT / delivery

RTT is measured per request ID, including send queue delay. Missing responses are excluded from RTT and included in delivery loss.
Values are medians across runs. Standalone v3 waits for each response/timeout; mixed throughput includes the drain interval. RTT includes send queue delay. Latency changes are informational.

| Scenario | Channel | Delivery % | Responses/s | p50 µs | p95 µs | p99 µs | Timeouts | Previous p95 delta | Delivery delta (pp) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| unreliable-only | unreliable | 100.000 | 12030.640 | 84.7 | 108.7 | 120.6 | 0.000 | -35.91% | 0.000 |
| reliable-baseline | reliable | 100.000 | 10055.415 | 87.3 | 117.5 | 137.2 | 0.000 | -39.43% | 0.000 |
| mixed | reliable | 100.000 | 39.780 | 134.8 | 350.3 | 620.6 | N/A | +35.04% | 0.000 |
| mixed | unreliable | 99.200 | 391.838 | 173.5 | 441.9 | 1111.6 | N/A | +13.54% | -0.600 |
