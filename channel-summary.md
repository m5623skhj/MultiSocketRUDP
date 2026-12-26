## Channel RTT / delivery

RTT is measured per request ID, including send queue delay. Missing responses are excluded from RTT and included in delivery loss.
Values are medians across runs. Standalone v3 waits for each response/timeout; mixed throughput includes the drain interval. RTT includes send queue delay. Latency changes are informational.

| Scenario | Channel | Delivery % | Responses/s | p50 µs | p95 µs | p99 µs | Timeouts | Previous p95 delta | Delivery delta (pp) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| unreliable-only | unreliable | 100.000 | 22532.723 | 35.5 | 66.4 | 80.8 | 0.000 | -60.76% | 0.000 |
| reliable-baseline | reliable | 100.000 | 19260.030 | 43.6 | 85.6 | 100.8 | 0.000 | -55.81% | 0.000 |
| mixed | reliable | 100.000 | 40.090 | 84.4 | 147.8 | 233.1 | N/A | -40.19% | 0.000 |
| mixed | unreliable | 99.700 | 399.698 | 122.6 | 232.6 | 1301.5 | N/A | -40.40% | 0.000 |
