## Channel RTT / delivery

RTT is measured per request ID, including send queue delay. Missing responses are excluded from RTT and included in delivery loss.
Values are medians across runs. Standalone v3 waits for each response/timeout; mixed throughput includes the drain interval. RTT includes send queue delay. Latency changes are informational.

| Scenario | Channel | Delivery % | Responses/s | p50 µs | p95 µs | p99 µs | Timeouts | Previous p95 delta | Delivery delta (pp) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| unreliable-only | unreliable | 100.000 | 6820.124 | 137.2 | 169.2 | 194.1 | 0.000 | +55.66% | 0.000 |
| reliable-baseline | reliable | 100.000 | 5087.528 | 167.1 | 193.7 | 218.2 | 0.000 | +64.85% | 0.000 |
| mixed | reliable | 100.000 | 39.330 | 145.3 | 247.1 | 277.5 | N/A | -29.46% | 0.000 |
| mixed | unreliable | 99.700 | 392.401 | 219.9 | 390.3 | 487.6 | N/A | -11.68% | 0.500 |
