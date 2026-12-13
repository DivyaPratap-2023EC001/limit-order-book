#include "lob/event_log.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

using namespace lob;

namespace {

class TempWalFile {
public:
    explicit TempWalFile(const std::string& tag) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::path("/tmp") /
                ("lob_wal_" + tag + "_" + std::to_string(::getpid()) + "_" + std::to_string(now) + ".wal");
    }

    ~TempWalFile() {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void expect_books_identical(const OrderBook& expected,
                            const OrderBook& actual,
                            const std::vector<OrderId>& seen_ids) {
    EXPECT_EQ(actual.order_count(), expected.order_count());
    EXPECT_EQ(actual.best_bid(), expected.best_bid());
    EXPECT_EQ(actual.best_ask(), expected.best_ask());
    EXPECT_EQ(actual.last_trade_seq(), expected.last_trade_seq());

    auto exp_bids = expected.top_levels(Side::Buy, 10000);
    auto act_bids = actual.top_levels(Side::Buy, 10000);
    ASSERT_EQ(act_bids.size(), exp_bids.size());
    for (std::size_t i = 0; i < exp_bids.size(); ++i) {
        EXPECT_EQ(act_bids[i].price, exp_bids[i].price);
        EXPECT_EQ(act_bids[i].quantity, exp_bids[i].quantity);
    }

    auto exp_asks = expected.top_levels(Side::Sell, 10000);
    auto act_asks = actual.top_levels(Side::Sell, 10000);
    ASSERT_EQ(act_asks.size(), exp_asks.size());
    for (std::size_t i = 0; i < exp_asks.size(); ++i) {
        EXPECT_EQ(act_asks[i].price, exp_asks[i].price);
        EXPECT_EQ(act_asks[i].quantity, exp_asks[i].quantity);
    }

    for (OrderId id : seen_ids) {
        EXPECT_EQ(actual.contains(id), expected.contains(id));
    }
}

}  // namespace

TEST(EventLog, Crc32MatchesStandardIeeeTestVector) {
    const std::string s = "123456789";
    const auto crc = compute_crc32(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
    EXPECT_EQ(crc, 0xCBF43926u);
}

TEST(EventLog, RecordRoundTripAndBitFlipDetection) {
    EventRecord in{EventType::AddLimit, Side::Sell, 42, 9001, 12345, 75};
    auto raw = encode_record(in);

    EventRecord out{};
    ASSERT_TRUE(decode_record(raw, out));
    EXPECT_EQ(out.type, in.type);
    EXPECT_EQ(out.side, in.side);
    EXPECT_EQ(out.seq, in.seq);
    EXPECT_EQ(out.order_id, in.order_id);
    EXPECT_EQ(out.price, in.price);
    EXPECT_EQ(out.quantity, in.quantity);

    // Flip one bit in price payload -> CRC must fail
    raw[26] ^= 0x04u;
    EXPECT_FALSE(decode_record(raw, out));
}

TEST(EventLog, BufferedFlushPoliciesWriteExpectedBytes) {
    TempWalFile tmp("flush_policies");

    {
        FlushPolicy manual{FlushMode::Manual, 64, 4096, false};
        EventLogWriter writer(tmp.path(), manual);
        writer.append_limit(1, Side::Buy, 100, 10);
        writer.append_limit(2, Side::Sell, 105, 10);
        EXPECT_EQ(writer.buffered_bytes(), 2 * kWalRecordSize);
        EXPECT_EQ(std::filesystem::file_size(tmp.path()), 0u);

        writer.flush();
        EXPECT_EQ(writer.buffered_bytes(), 0u);
        EXPECT_EQ(std::filesystem::file_size(tmp.path()), 2 * kWalRecordSize);
    }

    // Verify sync_on_flush=true path (fdatasync) works cleanly
    TempWalFile tmp_sync("fsync");
    {
        FlushPolicy synced{FlushMode::EveryRecord, 1, 4096, true};
        EventLogWriter writer(tmp_sync.path(), synced);
        EXPECT_EQ(writer.append_limit(1, Side::Buy, 100, 5), 1u);
        EXPECT_EQ(std::filesystem::file_size(tmp_sync.path()), kWalRecordSize);
    }
}

TEST(EventLog, MissingOrEmptyLogReplaysCleanly) {
    TempWalFile tmp("missing");
    OrderBook book;
    auto stats = replay_event_log(tmp.path(), book);
    EXPECT_EQ(stats.records_replayed, 0u);
    EXPECT_EQ(stats.last_seq, 0u);
    EXPECT_FALSE(stats.had_corrupt_tail);
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(EventLog, DeterministicCrashRecoveryAcrossRandomOrderFlow) {
    TempWalFile tmp("determinism");
    OrderBook live_book;
    std::vector<OrderId> seen_ids;
    std::vector<OrderId> active_ids;

    {
        FlushPolicy policy{FlushMode::EveryN, 128, 64 * 1024, false};
        EventLogWriter writer(tmp.path(), policy);

        std::mt19937_64 rng(20261213);
        std::uniform_int_distribution<int> action_dist(0, 99);
        std::uniform_int_distribution<int> side_dist(0, 1);
        std::uniform_int_distribution<int> offset_dist(-12, 12);
        std::uniform_int_distribution<Quantity> qty_dist(1, 40);

        OrderId next_id = 1;
        Price mid = 10000;
        std::vector<Trade> trades;

        for (int step = 0; step < 5000; ++step) {
            const int roll = action_dist(rng);
            const Side side = side_dist(rng) == 0 ? Side::Buy : Side::Sell;

            if (roll < 25 && !active_ids.empty()) {
                const std::size_t idx = rng() % active_ids.size();
                const OrderId id = active_ids[idx];
                active_ids[idx] = active_ids.back();
                active_ids.pop_back();

                writer.append_cancel(id);
                live_book.cancel(id);
            } else if (roll < 35) {
                const OrderId id = next_id++;
                const Quantity qty = qty_dist(rng);
                seen_ids.push_back(id);

                writer.append_market(id, side, qty);
                live_book.add_market(id, side, qty, trades);
            } else {
                const OrderId id = next_id++;
                const Price price = std::max<Price>(100, mid + offset_dist(rng));
                const Quantity qty = qty_dist(rng);
                seen_ids.push_back(id);
                active_ids.push_back(id);

                writer.append_limit(id, side, price, qty);
                live_book.add_limit(id, side, price, qty, trades);
            }

            if (step % 250 == 0) {
                mid = std::max<Price>(500, mid + (side == Side::Buy ? 1 : -1));
            }
        }
        writer.close();
    }

    // "Crash" -> fresh book -> replay WAL
    OrderBook recovered_book;
    auto stats = replay_event_log(tmp.path(), recovered_book);
    EXPECT_EQ(stats.records_replayed, 5000u);
    EXPECT_EQ(stats.last_seq, 5000u);
    EXPECT_FALSE(stats.had_corrupt_tail);
    EXPECT_EQ(stats.truncated_bytes, 0u);
    EXPECT_GT(stats.trades_replayed, 0u);

    expect_books_identical(live_book, recovered_book, seen_ids);
}

TEST(EventLog, TornPartialTailIsDetectedAndTruncatedCleanly) {
    TempWalFile tmp("torn_partial");
    OrderBook expected;

    {
        EventLogWriter writer(tmp.path());
        writer.append_limit(1, Side::Sell, 101, 10);
        expected.add_limit(1, Side::Sell, 101, 10);

        writer.append_limit(2, Side::Buy, 101, 4);
        expected.add_limit(2, Side::Buy, 101, 4);

        writer.append_limit(3, Side::Buy, 99, 20);
        expected.add_limit(3, Side::Buy, 99, 20);
        writer.close();
    }

    // Simulate crash mid-write: append 19 bytes of a partial 4th record
    {
        std::ofstream out(tmp.path(), std::ios::binary | std::ios::app);
        const char partial[19] = {'L', 'O', 'B', '1', 1, 1, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0};
        out.write(partial, sizeof(partial));
    }
    ASSERT_EQ(std::filesystem::file_size(tmp.path()), 3 * kWalRecordSize + 19);

    OrderBook recovered;
    auto stats = replay_event_log(tmp.path(), recovered, /*truncate_corrupt_tail=*/true);

    EXPECT_EQ(stats.records_replayed, 3u);
    EXPECT_EQ(stats.last_seq, 3u);
    EXPECT_TRUE(stats.had_corrupt_tail);
    EXPECT_EQ(stats.truncated_bytes, 19u);
    EXPECT_EQ(std::filesystem::file_size(tmp.path()), 3 * kWalRecordSize);

    expect_books_identical(expected, recovered, {1, 2, 3});
}

TEST(EventLog, CorruptedFinalRecordChecksumIsTruncatedAndAppendCanContinue) {
    TempWalFile tmp("corrupt_final");
    OrderBook expected;

    {
        EventLogWriter writer(tmp.path());
        writer.append_limit(1, Side::Buy, 100, 10);
        expected.add_limit(1, Side::Buy, 100, 10);
        writer.append_limit(2, Side::Sell, 105, 15);
        expected.add_limit(2, Side::Sell, 105, 15);
        // 3rd record will be corrupted
        writer.append_limit(3, Side::Buy, 105, 15);
        writer.close();
    }

    // Corrupt a byte inside the 3rd (final) record
    {
        std::fstream f(tmp.path(), std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(static_cast<std::streamoff>(2 * kWalRecordSize + 20));
        char byte = 0;
        f.read(&byte, 1);
        byte ^= 0x55;
        f.seekp(static_cast<std::streamoff>(2 * kWalRecordSize + 20));
        f.write(&byte, 1);
    }

    OrderBook recovered;
    auto stats = replay_event_log(tmp.path(), recovered, true);
    EXPECT_EQ(stats.records_replayed, 2u);
    EXPECT_EQ(stats.last_seq, 2u);
    EXPECT_TRUE(stats.had_corrupt_tail);
    EXPECT_EQ(stats.truncated_bytes, kWalRecordSize);
    EXPECT_EQ(std::filesystem::file_size(tmp.path()), 2 * kWalRecordSize);

    // Reopen writer in append mode continuing from stats.last_seq
    {
        EventLogWriter writer(tmp.path(), {}, stats.last_seq, /*append=*/true);
        EXPECT_EQ(writer.append_cancel(1), 3u);
        expected.cancel(1);
        writer.close();
    }

    OrderBook final_book;
    auto stats2 = replay_event_log(tmp.path(), final_book, true);
    EXPECT_EQ(stats2.records_replayed, 3u);
    EXPECT_EQ(stats2.last_seq, 3u);
    EXPECT_FALSE(stats2.had_corrupt_tail);
    expect_books_identical(expected, final_book, {1, 2, 3});
}

TEST(EventLog, MidLogCorruptionThrowsInsteadOfSilentTruncation) {
    TempWalFile tmp("mid_corrupt");

    {
        EventLogWriter writer(tmp.path());
        writer.append_limit(1, Side::Buy, 100, 10);
        writer.append_limit(2, Side::Buy, 101, 10);
        writer.append_limit(3, Side::Buy, 102, 10);
        writer.close();
    }

    // Corrupt the 2nd record (in the middle, NOT the tail)
    {
        std::fstream f(tmp.path(), std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(static_cast<std::streamoff>(1 * kWalRecordSize + 18));
        char byte = 0;
        f.read(&byte, 1);
        byte ^= 0xFF;
        f.seekp(static_cast<std::streamoff>(1 * kWalRecordSize + 18));
        f.write(&byte, 1);
    }

    OrderBook book;
    EXPECT_THROW(replay_event_log(tmp.path(), book, true), std::runtime_error);
}
