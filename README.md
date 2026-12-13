# Limit Order Book Exchange (C++20 + React)

A high-performance, fault-tolerant limit order book matching engine and mini stock exchange in **C++20** with a **React + TypeScript** trading dashboard, deterministic **48-byte CRC32 Write-Ahead Log (WAL)** crash recovery, single-writer concurrency, and a market-maker/taker bot load generator.

## Architecture

Clients / Bots (Market-Maker, Taker, Load Gen)
  -> Crow HTTP + WebSocket Server (REST: /orders, /book, /trades, /metrics; WS: /ws)
  -> BoundedQueue (mutex + condition variables + batch drain)
  -> Single-Writer Matching Engine Thread (validates order -> appends 48B CRC32 WAL -> matches/rests in OrderBook)
  -> BroadcastHub Thread (pushes live WebSocket updates, /trades tape, and OHLC candles)

## Measured Benchmarks (Release -O3 -DNDEBUG)

Measured on **13th Gen Intel Core i5-13450HX**, **GCC 15.2.0**, **Ubuntu (WSL2)** (full logs in docs/benchmarks.md):

* **Core OrderBook:** CancelOrder ~40.7 ns/op (24.54M ops/s via cached map/list iterators), AddLimitWithMatch ~34.5 ns/op (28.99M ops/s), MixedRealisticFlow ~60.7 ns/op (16.47M ops/s; 100k mixed p50 75 ns / p95 172 ns / p99 243 ns).
* **Single-Writer MatchingEngine:** 4-producer pipelined ~5.93M ops/s (169 ns/op), 1-producer buffered WAL ~3.92M ops/s (255 ns/op), 1-by-1 sync round-trip ~33.0k ops/s (p50 27.4 us / p95 38.5 us / p99 77.6 us).
* **HTTP Load Generator (bots/load_gen.py, 8 workers, 10k ops):** ~181 req/s HTTP throughput (client p50 44.0 ms / p99 48.5 ms) vs. server engine path p50 63.7 us / p95 161.3 us / p99 300.7 us.

## Quick Run

1. Build and run C++ tests: wsl ctest --test-dir ~/build/limit-order-book-release --output-on-failure
2. Start server: wsl ~/build/limit-order-book-release/lob_server --port 8080 --wal /tmp/lob_exchange.wal
3. Run bots: python3 bots/load_gen.py --mode demo --rate 20
4. Run dashboard: cd dashboard && npm install && npm run dev

## Live Dashboard Preview

![LOB Exchange Trading Dashboard](docs/images/dashboard.png)
