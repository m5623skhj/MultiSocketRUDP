## Channel RTT / delivery

RTT is measured per request ID, including send queue delay. Missing responses are excluded from RTT and included in delivery loss.
Values are medians across runs. Standalone v3 waits for each response/timeout; mixed throughput includes the drain interval. RTT includes send queue delay. Latency changes are informational.

| Scenario | Channel | Delivery % | Responses/s | p50 µs | p95 µs | p99 µs | Timeouts | Previous p95 delta | Delivery delta (pp) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| unreliable-only | unreliable | 100.000 | 6732.764 | 140.0 | 169.6 | 194.6 | 0.000 | +230.60% | 0.000 |
| reliable-baseline | reliable | 100.000 | 5110.841 | 165.4 | 194.0 | 227.6 | 0.000 | +187.83% | 0.000 |
| mixed | reliable | 100.000 | 39.462 | 159.6 | 259.4 | 342.7 | N/A | +99.85% | 0.000 |
| mixed | unreliable | 99.800 | 394.224 | 232.9 | 389.2 | 462.1 | N/A | +125.10% | 0.300 |
