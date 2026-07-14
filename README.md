# C++20 Market Data Feed Handler

Low-latency NASDAQ ITCH-style binary feed parser and full-depth order-book
reconstruction engine. The hot path is mmap-backed, zero-copy, pre-sized, and
benchmarked against a slower STL reference book.

## What Is Implemented

- compact ITCH-style messages: Add, Execute, Cancel, Delete, Replace, Trade
- mmap parser over packed message views; no message heap allocation or copying
- lifecycle-consistent synthetic feed generator
- optimized book: flat open-addressed order lookup, vector-backed price levels
- cached BBO and top-N level views per symbol
- reference book using STL maps for differential testing
- cache-line-aligned SPSC ring for decode/book handoff experiments
- benchmark harness with warmup, repeated runs, p50/p99/p99.9 latency, throughput

## Build

```sh
make
make test
make metrics
```

`make metrics` generates a 1M-message feed, replays it, prints a
`RESUME_METRICS` block, and writes `metrics.md`. Override
`METRICS_MESSAGES`, `METRICS_REPEATS`, or `METRICS_SYMBOLS` as needed.

## Wire Format

Each record is `uint16_be payload_length` followed by one payload. Every payload
starts with `type, stock_locate, tracking_number, timestamp_ns`. Integers are
big-endian; prices are fixed-point with four decimals; symbols are eight-byte
space-padded ASCII. The format is a documented subset modeled on TotalView-ITCH
5.0, not a complete exchange session protocol.

Payload sizes: Add 36B, Execute 31B, Cancel 23B, Delete 19B, Replace 35B,
Trade 44B.

## Book Design

The optimized book keeps orders in a flat linear-probing hash table keyed by
order reference. Each symbol owns bid/ask price-level vectors plus flat
price-to-index maps. This avoids tree nodes and keeps probe/level access mostly
contiguous. Add, execute, cancel, delete, and replace are expected O(1) after
pre-sizing; BBO reads are O(1). If the current best level is exhausted, the side
is scanned to rebuild the cached top-N view.

For the zero-allocation benchmark path, symbols and tables are pre-sized before
timing. The metrics report includes `optimized_hot_path_allocations`.

## Latest Metrics

Clean-clone `make metrics` result:

```text
messages_processed: 1000000
sustained_messages_per_sec: 6974639.65
latency_median_ns: 84
latency_p99_ns: 542
latency_p99_9_ns: 3084
optimized_hot_path_allocations: 0
optimized_vs_baseline_speedup: 1.306x
```

SPSC handoff is implemented but slower on this workload because decode is cheap
and queueing dominates. Real exchange deployment would also need SoupBinTCP
session handling, retransmit logic, NIC timestamping, symbol directory state,
and production CPU isolation.
