#include "lob/order_book.hpp"

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <numeric>
#include <random>
#include <vector>

using namespace lob;

namespace {

constexpr int kBatch = 1000;

struct WorkloadOp {
    enum class Kind : std::uint8_t { Limit, Market, Cancel };
    Kind     kind;
    OrderId  id;
    Side     side;
    Price    price;
    Quantity qty;
};

std::vector<WorkloadOp> build_mixed_workload(std::size_t count, std::uint32_t seed) {
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<int> action_dist(0, 99);
    std::uniform_int_distribution<int> side_dist(0, 1);
    std::uniform_int_distribution<int> offset_dist(-15, 15);
    std::uniform_int_distribution<Quantity> qty_dist(1, 50);

    std::vector<WorkloadOp> ops;
    ops.reserve(count);

    std::vector<OrderId> active_ids;
    active_ids.reserve(count);

    OrderId next_id = 1;
    Price mid = 10000;

    // Seed initial liquidity so early ops hit a populated book
    for (int i = 0; i < 200; ++i) {
        OrderId bid_id = next_id++;
        ops.push_back({WorkloadOp::Kind::Limit, bid_id, Side::Buy, mid - 1 - (i % 50), qty_dist(rng)});
        active_ids.push_back(bid_id);

        OrderId ask_id = next_id++;
        ops.push_back({WorkloadOp::Kind::Limit, ask_id, Side::Sell, mid + 1 + (i % 50), qty_dist(rng)});
        active_ids.push_back(ask_id);
    }

    while (ops.size() < count) {
        const int roll = action_dist(rng);
        const Side side = side_dist(rng) == 0 ? Side::Buy : Side::Sell;

        if (roll < 25 && !active_ids.empty()) {
            // 25% cancels
            const std::size_t idx = rng() % active_ids.size();
            const OrderId target = active_ids[idx];
            active_ids[idx] = active_ids.back();
            active_ids.pop_back();
            ops.push_back({WorkloadOp::Kind::Cancel, target, side, 0, 0});
        } else if (roll < 35) {
            // 10% market orders
            ops.push_back({WorkloadOp::Kind::Market, next_id++, side, 0, qty_dist(rng)});
        } else {
            // 65% limit orders (mix of passive and crossing around drifting mid)
            const Price price = std::max<Price>(100, mid + offset_dist(rng));
            const OrderId id = next_id++;
            ops.push_back({WorkloadOp::Kind::Limit, id, side, price, qty_dist(rng)});
            active_ids.push_back(id);
        }

        if (ops.size() % 500 == 0) {
            mid = std::max<Price>(500, mid + (side == Side::Buy ? 1 : -1));
        }
    }
    return ops;
}

void execute_op(OrderBook& book, const WorkloadOp& op) {
    if (op.kind == WorkloadOp::Kind::Limit) {
        auto trades = book.add_limit(op.id, op.side, op.price, op.qty);
        benchmark::DoNotOptimize(trades);
    } else if (op.kind == WorkloadOp::Kind::Market) {
        auto trades = book.add_market(op.id, op.side, op.qty);
        benchmark::DoNotOptimize(trades);
    } else {
        bool ok = book.cancel(op.id);
        benchmark::DoNotOptimize(ok);
    }
}

}  // namespace

static void BM_AddLimitNoMatch(benchmark::State& state) {
    std::unique_ptr<OrderBook> book;
    for (auto _ : state) {
        state.PauseTiming();
        book = std::make_unique<OrderBook>();
        OrderId id = 1;
        for (int i = 0; i < 100; ++i) {
            book->add_limit(id++, Side::Buy, 9900 - i, 10);
            book->add_limit(id++, Side::Sell, 10100 + i, 10);
        }
        state.ResumeTiming();

        for (int i = 0; i < kBatch; ++i) {
            auto trades = book->add_limit(id++, Side::Buy, 9900 - (i % 100), 10);
            benchmark::DoNotOptimize(trades);
        }
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
}
BENCHMARK(BM_AddLimitNoMatch);

static void BM_AddLimitWithMatch(benchmark::State& state) {
    std::unique_ptr<OrderBook> book;
    for (auto _ : state) {
        state.PauseTiming();
        book = std::make_unique<OrderBook>();
        OrderId id = 1;
        for (int i = 0; i < kBatch; ++i) {
            book->add_limit(id++, Side::Sell, 10000 + (i % 50), 10);
        }
        state.ResumeTiming();

        for (int i = 0; i < kBatch; ++i) {
            auto trades = book->add_limit(id++, Side::Buy, 10100, 10);
            benchmark::DoNotOptimize(trades);
        }
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
}
BENCHMARK(BM_AddLimitWithMatch);

static void BM_CancelOrder(benchmark::State& state) {
    std::vector<OrderId> ids(kBatch);
    std::iota(ids.begin(), ids.end(), OrderId{1});
    std::mt19937_64 rng(42);
    std::shuffle(ids.begin(), ids.end(), rng);

    std::unique_ptr<OrderBook> book;
    for (auto _ : state) {
        state.PauseTiming();
        book = std::make_unique<OrderBook>();
        for (int i = 0; i < kBatch; ++i) {
            book->add_limit(static_cast<OrderId>(i + 1), Side::Buy, 9900 - (i % 100), 10);
        }
        state.ResumeTiming();

        for (OrderId id : ids) {
            bool ok = book->cancel(id);
            benchmark::DoNotOptimize(ok);
        }
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
}
BENCHMARK(BM_CancelOrder);

static void BM_MixedRealisticFlow(benchmark::State& state) {
    constexpr std::size_t kOps = 20000;
    const auto ops = build_mixed_workload(kOps, 1337);
    std::unique_ptr<OrderBook> book;

    for (auto _ : state) {
        state.PauseTiming();
        book = std::make_unique<OrderBook>();
        state.ResumeTiming();

        for (const auto& op : ops) {
            execute_op(*book, op);
        }
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kOps));
}
BENCHMARK(BM_MixedRealisticFlow);

static void BM_MixedLatencyPercentiles(benchmark::State& state) {
    constexpr std::size_t kOps = 100000;
    const auto ops = build_mixed_workload(kOps, 2026);
    std::vector<double> latencies_ns;
    latencies_ns.reserve(kOps);

    for (auto _ : state) {
        latencies_ns.clear();
        OrderBook book;

        for (const auto& op : ops) {
            const auto t0 = std::chrono::steady_clock::now();
            execute_op(book, op);
            const auto t1 = std::chrono::steady_clock::now();
            latencies_ns.push_back(
                static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count())
            );
        }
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
BENCHMARK(BM_MixedLatencyPercentiles)->Iterations(1);

static void BM_AddLimitWithMatch_ReuseBuf(benchmark::State& state) {
    std::unique_ptr<OrderBook> book;
    std::vector<Trade> trades;
    trades.reserve(16);

    for (auto _ : state) {
        state.PauseTiming();
        book = std::make_unique<OrderBook>();
        OrderId id = 1;
        for (int i = 0; i < kBatch; ++i) {
            book->add_limit(id++, Side::Sell, 10000 + (i % 50), 10, trades);
        }
        state.ResumeTiming();

        for (int i = 0; i < kBatch; ++i) {
            book->add_limit(id++, Side::Buy, 10100, 10, trades);
            benchmark::DoNotOptimize(trades.data());
        }
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
}
BENCHMARK(BM_AddLimitWithMatch_ReuseBuf);

static void BM_MixedRealisticFlow_ReuseBuf(benchmark::State& state) {
    constexpr std::size_t kOps = 20000;
    const auto ops = build_mixed_workload(kOps, 1337);
    std::unique_ptr<OrderBook> book;
    std::vector<Trade> trades;
    trades.reserve(64);

    for (auto _ : state) {
        state.PauseTiming();
        book = std::make_unique<OrderBook>();
        state.ResumeTiming();

        for (const auto& op : ops) {
            if (op.kind == WorkloadOp::Kind::Limit) {
                book->add_limit(op.id, op.side, op.price, op.qty, trades);
                benchmark::DoNotOptimize(trades.data());
            } else if (op.kind == WorkloadOp::Kind::Market) {
                book->add_market(op.id, op.side, op.qty, trades);
                benchmark::DoNotOptimize(trades.data());
            } else {
                bool ok = book->cancel(op.id);
                benchmark::DoNotOptimize(ok);
            }
        }
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kOps));
}
BENCHMARK(BM_MixedRealisticFlow_ReuseBuf);
