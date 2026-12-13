# Roadmap

| Phase | Goal |
|---|---|
| 0 | Environment and repo |
| 1 | Matching engine core (types, OrderBook, tests, sanitizers, depth snapshot, trade sequence numbers) |
| 2 | Benchmark the engine (Google Benchmark, baseline numbers, one targeted optimization) |
| 3 | Event log and crash recovery (format, writer, replay, determinism test, torn-write handling) |
| 4 | Single-writer concurrency (command queue, matching thread, ThreadSanitizer) |
| 5 | REST + WebSocket server (Crow or Drogon) |
| 6 | Bots and load generator |
| 7 | React + TypeScript dashboard |
| 8 | CI, Docker, deploy, README with measured numbers |

Minimum resume version: phases 0-5 plus a basic phase 8.
