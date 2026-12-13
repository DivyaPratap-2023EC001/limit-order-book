#include "lob/matching_engine.hpp"

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace lob;

namespace {

struct Op {
    enum class Kind : std::uint8_t { Limit, Market, Cancel };
    Kind     kind;
    OrderId  id;
    Side     side;
    Price    price;
    Quantity qty;
};

std::vector<Op> build_ops(std::size_t count, OrderId id_base, std::uint32_t seed) {
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<int> roll_dist(0, 99);
    std::uniform_int_distribution<int> side_dist(0, 1);
    std::uniform_int_distribution<int> offset_dist(-15, 15);
    std::uniform_int_distribution<Quantity> qty_dist(1, 50);

    std::vector<Op> ops;
    ops.reserve(count);
    std::vector<OrderId> active;
    active.reserve(count);

    OrderId next_id = id_base;
    Price mid = 10000;

    for (std::size_t i = 0; i < count; ++i) {
        const int roll = roll_dist(rng);
        const Side side = side_dist(rng) == 0 ? Side::Buy : Side::Sell;

        if (roll < 25 && !active.empty()) {
            const std::size_t idx = rng() % active.size();
            const OrderId target = active[idx];
            active[idx] = active.back();
            active.pop_back();
            ops.push_back({Op::Kind::Cancel, target, side, 0, 0});
        } else if (roll < 35) {
            ops.push_back({Op::Kind::Market, next_id++, side, 0, qty_dist(rng)});
        } else {
            const OrderId id = next_id++;
            active.push_back(id);
            ops.push_back({Op::Kind::Limit, id, side, mid + offset_dist(rng), qty_dist(rng)});
        }
    }
    return ops;
}

void enqueue_op(MatchingEngine& engine, const Op& op) {
    if (op.kind == Op::Kind::Limit) {
        engine.enqueue_limit(op.id, op.side, op.price, op.qty);
    } else if (op.kind == Op::Kind::Market) {
        engine.enqueue_market(op.id, op.side, op.qty);
    } else {
        engine.enqueue_cancel(op.id);
    }
}

}  // namespace

static void BM_Engine1ProducerPipelined_NoWal(benchmark::State& state) {
    constexpr std::size_t kOps = 50000;
    const auto ops = build_ops(kOps, 1, 1337);

    for (auto _ : state) {
        MatchingEngine engine;
        for (const auto& op : ops) {
            enqueue_op(engine, op);
        }
        engine.stop();  // includes full drain
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kOps));
}
BENCHMARK(BM_Engine1ProducerPipelined_NoWal)->UseRealTime();

static void BM_Engine4ProducersPipelined_NoWal(benchmark::State& state) {
    constexpr int kProducers = 4;
    constexpr std::size_t kPerProducer = 25000;
    std::vector<std::vector<Op>> streams;
    for (int p = 0; p < kProducers; ++p) {
        streams.push_back(build_ops(kPerProducer, static_cast<OrderId>(p + 1) * 1000000ULL, 2000 + p));
    }

    for (auto _ : state) {
        MatchingEngine engine;
        std::vector<std::thread> threads;
        threads.reserve(kProducers);
        for (int p = 0; p < kProducers; ++p) {
            threads.emplace_back([&, p] {
                for (const auto& op : streams[p]) {
                    enqueue_op(engine, op);
                }
            });
        }
        for (auto& t : threads) t.join();
        engine.stop();
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kProducers * kPerProducer));
}
BENCHMARK(BM_Engine4ProducersPipelined_NoWal)->UseRealTime();

static void BM_Engine1ProducerPipelined_WalBuffered(benchmark::State& state) {
    constexpr std::size_t kOps = 50000;
    const auto ops = build_ops(kOps, 1, 4242);
    const std::filesystem::path wal_path =
        std::filesystem::path("/tmp") / ("lob_bench_wal_" + std::to_string(::getpid()) + ".wal");

    for (auto _ : state) {
        std::error_code ec;
        std::filesystem::remove(wal_path, ec);

        MatchingEngineConfig cfg;
        cfg.wal_path = wal_path;
        cfg.wal_flush_policy = FlushPolicy{FlushMode::EveryN, 256, 64 * 1024, false};
        MatchingEngine engine(cfg);
        for (const auto& op : ops) {
            enqueue_op(engine, op);
        }
        engine.stop();
    }

    std::error_code ec;
    std::filesystem::remove(wal_path, ec);
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kOps));
}
BENCHMARK(BM_Engine1ProducerPipelined_WalBuffered)->UseRealTime();

static void BM_EngineSyncRoundTripLatency(benchmark::State& state) {
    constexpr std::size_t kOps = 20000;
    const auto ops = build_ops(kOps, 1, 9999);
    std::vector<double> latencies_ns;
    latencies_ns.reserve(kOps);

    for (auto _ : state) {
        latencies_ns.clear();
        MatchingEngine engine;
        for (const auto& op : ops) {
            const auto t0 = std::chrono::steady_clock::now();
            if (op.kind == Op::Kind::Limit) {
                auto r = engine.submit_limit(op.id, op.side, op.price, op.qty);
                benchmark::DoNotOptimize(r);
            } else if (op.kind == Op::Kind::Market) {
                auto r = engine.submit_market(op.id, op.side, op.qty);
                benchmark::DoNotOptimize(r);
            } else {
                auto r = engine.submit_cancel(op.id);
                benchmark::DoNotOptimize(r);
            }
            const auto t1 = std::chrono::steady_clock::now();
            latencies_ns.push_back(
                static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count())
            );
        }
        engine.stop();
    }

    std::sort(latencies_ns.begin(), latencies_ns.end());
    auto pct = [&](double p) {
        const std::size_t idx = std::min(latencies_ns.size() - 1,
                                         static_cast<std::size_t>(p * static_cast<double>(latencies_ns.size())));
        return latencies_ns[idx];
    };
    state.counters["p50_ns"] = pct(0.50);
    state.counters["p95_ns"] = pct(0.95);
    state.counters["p99_ns"] = pct(0.99);
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kOps));
}
BENCHMARK(BM_EngineSyncRoundTripLatency)->Iterations(1)->UseRealTime();
