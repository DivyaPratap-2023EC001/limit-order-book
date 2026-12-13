#pragma once

#include "lob/bounded_queue.hpp"
#include "lob/event_log.hpp"
#include "lob/order_book.hpp"
#include "lob/types.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace lob {

struct OrderResult {
    bool               ok{true};
    std::string        error;
    std::vector<Trade> trades;
};

struct CancelResult {
    bool cancelled{false};
};

struct BookSnapshot {
    std::optional<Price>    best_bid;
    std::optional<Price>    best_ask;
    std::vector<DepthLevel> bids;
    std::vector<DepthLevel> asks;
    std::size_t             order_count{0};
    Sequence                last_trade_seq{0};
};

struct EngineStats {
    std::uint64_t commands_processed{0};
    std::uint64_t trades_executed{0};
    Sequence      last_wal_seq{0};
    std::size_t   order_count{0};
    std::size_t   queue_depth{0};
};

using TradeCallback = std::function<void(const std::vector<Trade>&)>;

struct MatchingEngineConfig {
    std::size_t                          queue_capacity{65536};
    std::size_t                          batch_drain_size{64};
    std::optional<std::filesystem::path> wal_path;
    FlushPolicy                          wal_flush_policy{};
    bool                                 truncate_corrupt_tail{true};
    TradeCallback                        on_trades;
};

class MatchingEngine {
public:
    explicit MatchingEngine(MatchingEngineConfig config = {});
    ~MatchingEngine();

    MatchingEngine(const MatchingEngine&) = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;

    // Synchronous request/reply helpers (thread-safe, multi-producer).
    OrderResult  submit_limit(OrderId id, Side side, Price price, Quantity quantity);
    OrderResult  submit_market(OrderId id, Side side, Quantity quantity);
    CancelResult submit_cancel(OrderId id);
    BookSnapshot snapshot(std::size_t max_levels = 10);
    EngineStats  stats();
    std::vector<Order> open_orders(std::size_t max_orders = 100);

    // High-throughput pipelined fire-and-forget enqueue (no promise/future round trip).
    bool enqueue_limit(OrderId id, Side side, Price price, Quantity quantity);
    bool enqueue_market(OrderId id, Side side, Quantity quantity);
    bool enqueue_cancel(OrderId id);

    // Drains all queued commands, flushes WAL, and joins the matching thread.
    void stop();

    const ReplayStats& replay_stats() const noexcept { return replay_stats_; }
    std::size_t        queue_depth() const { return queue_.size(); }

private:
    struct AddLimitCmd {
        OrderId                       id;
        Side                          side;
        Price                         price;
        Quantity                      quantity;
        std::unique_ptr<std::promise<OrderResult>> reply;
    };

    struct AddMarketCmd {
        OrderId                       id;
        Side                          side;
        Quantity                      quantity;
        std::unique_ptr<std::promise<OrderResult>> reply;
    };

    struct CancelCmd {
        OrderId                        id;
        std::unique_ptr<std::promise<CancelResult>> reply;
    };

    struct SnapshotCmd {
        std::size_t                    max_levels;
        std::unique_ptr<std::promise<BookSnapshot>> reply;
    };

    struct OpenOrdersCmd {
        std::size_t                                      max_orders;
        std::unique_ptr<std::promise<std::vector<Order>>> reply;
    };

    struct StatsCmd {
        std::unique_ptr<std::promise<EngineStats>> reply;
    };

    using Command = std::variant<AddLimitCmd, AddMarketCmd, CancelCmd, SnapshotCmd, OpenOrdersCmd, StatsCmd>;

    void run();
    void handle(AddLimitCmd& cmd);
    void handle(AddMarketCmd& cmd);
    void handle(CancelCmd& cmd);
    void handle(SnapshotCmd& cmd);
    void handle(OpenOrdersCmd& cmd);
    void handle(StatsCmd& cmd);

    MatchingEngineConfig            config_;
    ReplayStats                     replay_stats_{};
    OrderBook                       book_;
    std::unique_ptr<EventLogWriter> wal_;
    std::vector<Trade>              trade_buf_;
    std::uint64_t                   commands_processed_{0};
    std::uint64_t                   trades_executed_{0};

    BoundedQueue<Command>           queue_;
    std::atomic<bool>               stopped_{false};
    std::thread                     worker_;
};

}  // namespace lob
