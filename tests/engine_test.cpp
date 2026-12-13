#include "lob/matching_engine.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace lob;

namespace {

class TempEngineWal {
public:
    explicit TempEngineWal(const std::string& tag) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::path("/tmp") /
                ("lob_engine_" + tag + "_" + std::to_string(::getpid()) + "_" + std::to_string(now) + ".wal");
    }

    ~TempEngineWal() {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

}  // namespace

TEST(BoundedQueue, MultiProducerSingleConsumerPreservesAllItems) {
    BoundedQueue<std::uint64_t> q(128);
    constexpr int kProducers = 4;
    constexpr std::uint64_t kPerProducer = 2500;

    std::uint64_t consumed_sum = 0;
    std::uint64_t consumed_count = 0;

    std::thread consumer([&] {
        std::vector<std::uint64_t> batch;
        batch.reserve(32);
        while (q.pop_batch(batch, 32) > 0) {
            for (std::uint64_t v : batch) {
                consumed_sum += v;
                ++consumed_count;
            }
        }
    });

    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&, p] {
            const std::uint64_t base = static_cast<std::uint64_t>(p) * kPerProducer + 1;
            for (std::uint64_t i = 0; i < kPerProducer; ++i) {
                EXPECT_TRUE(q.push(base + i));
            }
        });
    }

    for (auto& t : producers) t.join();
    q.close();
    consumer.join();

    const std::uint64_t total = kProducers * kPerProducer;
    EXPECT_EQ(consumed_count, total);
    EXPECT_EQ(consumed_sum, total * (total + 1) / 2);
}

TEST(MatchingEngine, SyncCommandsValidateWithoutPollutingState) {
    TempEngineWal wal("validation");
    MatchingEngineConfig cfg;
    cfg.wal_path = wal.path();
    cfg.wal_flush_policy = FlushPolicy{FlushMode::EveryRecord, 1, 4096, false};

    MatchingEngine engine(cfg);

    auto bad_qty = engine.submit_limit(1, Side::Buy, 100, 0);
    EXPECT_FALSE(bad_qty.ok);

    auto bad_price = engine.submit_limit(1, Side::Buy, -5, 10);
    EXPECT_FALSE(bad_price.ok);

    auto ok1 = engine.submit_limit(1, Side::Sell, 100, 10);
    ASSERT_TRUE(ok1.ok);
    EXPECT_TRUE(ok1.trades.empty());

    auto dup = engine.submit_limit(1, Side::Buy, 100, 5);
    EXPECT_FALSE(dup.ok);

    auto fill = engine.submit_limit(2, Side::Buy, 100, 6);
    ASSERT_TRUE(fill.ok);
    ASSERT_EQ(fill.trades.size(), 1u);
    EXPECT_EQ(fill.trades[0].quantity, 6u);
    EXPECT_EQ(fill.trades[0].seq, 1u);

    auto c1 = engine.submit_cancel(1);
    EXPECT_TRUE(c1.cancelled);
    auto c2 = engine.submit_cancel(1);
    EXPECT_FALSE(c2.cancelled);

    auto st = engine.stats();
    EXPECT_EQ(st.last_wal_seq, 3u);  // only valid limit #1, limit #2, cancel #1 logged
    EXPECT_EQ(st.order_count, 0u);
    engine.stop();
}

TEST(MatchingEngine, MultiProducerConcurrentFlowMaintainsUncrossedBook) {
    MatchingEngine engine;
    constexpr int kProducers = 4;
    constexpr int kOpsPerProducer = 2500;

    std::atomic<bool> stop_reader{false};
    std::thread reader([&] {
        while (!stop_reader.load(std::memory_order_relaxed)) {
            auto snap = engine.snapshot(5);
            if (snap.best_bid.has_value() && snap.best_ask.has_value()) {
                EXPECT_LT(*snap.best_bid, *snap.best_ask);
            }
        }
    });

    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&, p] {
            std::mt19937_64 rng(static_cast<std::uint64_t>(1000 + p));
            std::uniform_int_distribution<int> roll_dist(0, 99);
            std::uniform_int_distribution<int> side_dist(0, 1);
            std::uniform_int_distribution<int> offset_dist(-10, 10);
            std::uniform_int_distribution<Quantity> qty_dist(1, 30);

            OrderId next_id = static_cast<OrderId>(p + 1) * 1000000ULL;
            std::vector<OrderId> my_ids;
            my_ids.reserve(kOpsPerProducer);

            for (int i = 0; i < kOpsPerProducer; ++i) {
                const int roll = roll_dist(rng);
                const Side side = side_dist(rng) == 0 ? Side::Buy : Side::Sell;
                if (roll < 25 && !my_ids.empty()) {
                    const std::size_t idx = rng() % my_ids.size();
                    const OrderId target = my_ids[idx];
                    my_ids[idx] = my_ids.back();
                    my_ids.pop_back();
                    EXPECT_TRUE(engine.enqueue_cancel(target));
                } else if (roll < 35) {
                    EXPECT_TRUE(engine.enqueue_market(next_id++, side, qty_dist(rng)));
                } else {
                    const OrderId id = next_id++;
                    my_ids.push_back(id);
                    EXPECT_TRUE(engine.enqueue_limit(id, side, 10000 + offset_dist(rng), qty_dist(rng)));
                }
            }
        });
    }

    for (auto& t : producers) t.join();
    stop_reader.store(true, std::memory_order_relaxed);
    reader.join();

    auto st = engine.stats();
    EXPECT_EQ(st.commands_processed, static_cast<std::uint64_t>(kProducers * kOpsPerProducer));
    EXPECT_GT(st.trades_executed, 0u);

    auto final_snap = engine.snapshot(20);
    if (final_snap.best_bid.has_value() && final_snap.best_ask.has_value()) {
        EXPECT_LT(*final_snap.best_bid, *final_snap.best_ask);
    }
    engine.stop();
}

TEST(MatchingEngine, MultiProducerWalRestartRebuildsIdenticalBook) {
    TempEngineWal wal("concurrent_recovery");
    BookSnapshot snap_before_crash;
    Sequence wal_seq_before = 0;

    {
        MatchingEngineConfig cfg;
        cfg.wal_path = wal.path();
        cfg.wal_flush_policy = FlushPolicy{FlushMode::EveryN, 128, 64 * 1024, false};
        MatchingEngine engine(cfg);

        constexpr int kProducers = 4;
        constexpr int kOps = 1000;
        std::vector<std::thread> producers;

        for (int p = 0; p < kProducers; ++p) {
            producers.emplace_back([&, p] {
                std::mt19937_64 rng(static_cast<std::uint64_t>(5000 + p));
                std::uniform_int_distribution<int> offset_dist(-8, 8);
                std::uniform_int_distribution<Quantity> qty_dist(1, 25);
                OrderId next_id = static_cast<OrderId>(p + 1) * 100000ULL;

                for (int i = 0; i < kOps; ++i) {
                    const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
                    if (i % 5 == 0 && i > 0) {
                        engine.enqueue_cancel(next_id - 1);
                    } else {
                        engine.enqueue_limit(next_id++, side, 10000 + offset_dist(rng), qty_dist(rng));
                    }
                }
            });
        }

        for (auto& t : producers) t.join();
        snap_before_crash = engine.snapshot(1000);
        wal_seq_before = engine.stats().last_wal_seq;
        engine.stop();
    }

    // Restart a brand-new engine from the WAL
    MatchingEngineConfig cfg2;
    cfg2.wal_path = wal.path();
    MatchingEngine restarted(cfg2);

    EXPECT_EQ(restarted.replay_stats().last_seq, wal_seq_before);
    auto snap_after = restarted.snapshot(1000);

    EXPECT_EQ(snap_after.order_count, snap_before_crash.order_count);
    EXPECT_EQ(snap_after.best_bid, snap_before_crash.best_bid);
    EXPECT_EQ(snap_after.best_ask, snap_before_crash.best_ask);
    EXPECT_EQ(snap_after.last_trade_seq, snap_before_crash.last_trade_seq);
    ASSERT_EQ(snap_after.bids.size(), snap_before_crash.bids.size());
    for (std::size_t i = 0; i < snap_after.bids.size(); ++i) {
        EXPECT_EQ(snap_after.bids[i].price, snap_before_crash.bids[i].price);
        EXPECT_EQ(snap_after.bids[i].quantity, snap_before_crash.bids[i].quantity);
    }
    ASSERT_EQ(snap_after.asks.size(), snap_before_crash.asks.size());
    for (std::size_t i = 0; i < snap_after.asks.size(); ++i) {
        EXPECT_EQ(snap_after.asks[i].price, snap_before_crash.asks[i].price);
        EXPECT_EQ(snap_after.asks[i].quantity, snap_before_crash.asks[i].quantity);
    }

    // Submit one more order after restart and verify WAL sequence advances cleanly
    auto post = restarted.submit_limit(9999999ULL, Side::Buy, 100, 10);
    ASSERT_TRUE(post.ok);
    EXPECT_EQ(restarted.stats().last_wal_seq, wal_seq_before + 1);
    restarted.stop();
}

TEST(MatchingEngine, TradeCallbackReceivesMonotonicSequences) {
    std::vector<Sequence> seen_seqs;
    MatchingEngineConfig cfg;
    cfg.on_trades = [&](const std::vector<Trade>& trades) {
        for (const auto& t : trades) {
            seen_seqs.push_back(t.seq);
        }
    };

    MatchingEngine engine(cfg);
    engine.submit_limit(1, Side::Sell, 100, 5);
    engine.submit_limit(2, Side::Sell, 101, 5);
    engine.submit_limit(3, Side::Buy, 102, 8);
    engine.submit_market(4, Side::Buy, 2);
    engine.stop();  // joins worker thread before reading seen_seqs

    ASSERT_EQ(seen_seqs.size(), 3u);
    EXPECT_EQ(seen_seqs[0], 1u);
    EXPECT_EQ(seen_seqs[1], 2u);
    EXPECT_EQ(seen_seqs[2], 3u);
}
