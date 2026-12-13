# Matching Engine Benchmarks

## Test Environment
* **CPU:** 13th Gen Intel Core i5-13450HX (16 logical CPUs, 48 KiB L1d / 1.25 MiB L2 / 20 MiB L3)
* **Compiler:** GCC 15.2.0 (`-std=c++20`, `-O3 -DNDEBUG`, CMake `Release` build via Ninja)
* **OS:** Ubuntu on WSL2
* **Harness:** Google Benchmark v1.9.4 (`benchmarks/order_book_bench.cpp`)

## Baseline (Commit after Phase 1.5)

| Benchmark | Ops / Iter | Time / Op | Throughput | Percentiles |
| :--- | :---: | :---: | :---: | :--- |
| `BM_AddLimitNoMatch` | 1,000 | 40.8 ns | 24.53M ops/s | — |
| `BM_AddLimitWithMatch` | 1,000 | 43.6 ns | 22.95M ops/s | — |
| `BM_CancelOrder` | 1,000 | 71.2 ns | 14.05M ops/s | — |
| `BM_MixedRealisticFlow` | 20,000 | 68.7 ns | 14.56M ops/s | — |
| `BM_MixedLatencyPercentiles` | 100,000 | 114.4 ns* | 8.74M ops/s* | p50: `77 ns`, p95: `179 ns`, p99: `263 ns` |

*\*`BM_MixedLatencyPercentiles` wraps each individual operation in `std::chrono::steady_clock::now()`, which adds ~25–45 ns of clock overhead per op.*

### Bottlenecks Identified from Baseline
1. **`BM_CancelOrder` (71.2 ns/op) is 74% slower than `BM_AddLimitNoMatch` (40.8 ns/op):** `Locator` stores `Price`, forcing an $O(\log P)$ red-black tree search (`std::map::find`) with unpredictable branches on every random cancel.
2. **Per-call `std::vector<Trade>` allocation:** Every matching `add_limit()` / `add_market()` allocates and frees a fresh `std::vector<Trade>` on the heap instead of letting hot-path callers reuse a pre-allocated buffer.
