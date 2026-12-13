#include "lob/matching_engine.hpp"

#include <stdexcept>
#include <utility>

namespace lob {

MatchingEngine::MatchingEngine(MatchingEngineConfig config)
    : config_(std::move(config)),
      queue_(config_.queue_capacity) {
    if (config_.batch_drain_size == 0) {
        config_.batch_drain_size = 1;
    }
    trade_buf_.reserve(64);

    if (config_.wal_path.has_value()) {
        replay_stats_ = replay_event_log(*config_.wal_path, book_, config_.truncate_corrupt_tail);
        wal_ = std::make_unique<EventLogWriter>(
            *config_.wal_path,
            config_.wal_flush_policy,
            replay_stats_.last_seq,
            /*append=*/true);
    }

    worker_ = std::thread([this] { run(); });
}

MatchingEngine::~MatchingEngine() {
    stop();
}

void MatchingEngine::stop() {
    if (stopped_.exchange(true)) {
        return;
    }
    queue_.close();
    if (worker_.joinable()) {
        worker_.join();
    }
}

OrderResult MatchingEngine::submit_limit(OrderId id, Side side, Price price, Quantity quantity) {
    auto promise = std::make_unique<std::promise<OrderResult>>();
    auto fut = promise->get_future();
    if (!queue_.push(AddLimitCmd{id, side, price, quantity, std::move(promise)})) {
        throw std::runtime_error("MatchingEngine is stopped");
    }
    return fut.get();
}

OrderResult MatchingEngine::submit_market(OrderId id, Side side, Quantity quantity) {
    auto promise = std::make_unique<std::promise<OrderResult>>();
    auto fut = promise->get_future();
    if (!queue_.push(AddMarketCmd{id, side, quantity, std::move(promise)})) {
        throw std::runtime_error("MatchingEngine is stopped");
    }
    return fut.get();
}

CancelResult MatchingEngine::submit_cancel(OrderId id) {
    auto promise = std::make_unique<std::promise<CancelResult>>();
    auto fut = promise->get_future();
    if (!queue_.push(CancelCmd{id, std::move(promise)})) {
        throw std::runtime_error("MatchingEngine is stopped");
    }
    return fut.get();
}

BookSnapshot MatchingEngine::snapshot(std::size_t max_levels) {
    auto promise = std::make_unique<std::promise<BookSnapshot>>();
    auto fut = promise->get_future();
    if (!queue_.push(SnapshotCmd{max_levels, std::move(promise)})) {
        throw std::runtime_error("MatchingEngine is stopped");
    }
    return fut.get();
}

std::vector<Order> MatchingEngine::open_orders(std::size_t max_orders) {
    auto promise = std::make_unique<std::promise<std::vector<Order>>>();
    auto fut = promise->get_future();
    if (!queue_.push(OpenOrdersCmd{max_orders, std::move(promise)})) {
        throw std::runtime_error("MatchingEngine is stopped");
    }
    return fut.get();
}

EngineStats MatchingEngine::stats() {
    auto promise = std::make_unique<std::promise<EngineStats>>();
    auto fut = promise->get_future();
    if (!queue_.push(StatsCmd{std::move(promise)})) {
        throw std::runtime_error("MatchingEngine is stopped");
    }
    return fut.get();
}

bool MatchingEngine::enqueue_limit(OrderId id, Side side, Price price, Quantity quantity) {
    return queue_.push(AddLimitCmd{id, side, price, quantity, nullptr});
}

bool MatchingEngine::enqueue_market(OrderId id, Side side, Quantity quantity) {
    return queue_.push(AddMarketCmd{id, side, quantity, nullptr});
}

bool MatchingEngine::enqueue_cancel(OrderId id) {
    return queue_.push(CancelCmd{id, nullptr});
}

void MatchingEngine::run() {
    std::vector<Command> batch;
    batch.reserve(config_.batch_drain_size);

    while (queue_.pop_batch(batch, config_.batch_drain_size) > 0) {
        for (auto& cmd : batch) {
            std::visit([this](auto& c) { handle(c); }, cmd);
        }
    }

    if (wal_) {
        wal_->close();
    }
}

void MatchingEngine::handle(AddLimitCmd& cmd) {
    ++commands_processed_;

    if (cmd.quantity == 0) {
        if (cmd.reply) cmd.reply->set_value(OrderResult{false, "quantity must be > 0", {}});
        return;
    }
    if (cmd.price <= 0) {
        if (cmd.reply) cmd.reply->set_value(OrderResult{false, "price must be > 0", {}});
        return;
    }
    if (book_.contains(cmd.id)) {
        if (cmd.reply) cmd.reply->set_value(OrderResult{false, "duplicate order id", {}});
        return;
    }

    if (wal_) {
        wal_->append_limit(cmd.id, cmd.side, cmd.price, cmd.quantity);
    }

    book_.add_limit(cmd.id, cmd.side, cmd.price, cmd.quantity, trade_buf_);
    trades_executed_ += trade_buf_.size();

    if (config_.on_trades && !trade_buf_.empty()) {
        config_.on_trades(trade_buf_);
    }

    if (cmd.reply) {
        cmd.reply->set_value(OrderResult{true, {}, trade_buf_});
    }
}

void MatchingEngine::handle(AddMarketCmd& cmd) {
    ++commands_processed_;

    if (cmd.quantity == 0) {
        if (cmd.reply) cmd.reply->set_value(OrderResult{false, "quantity must be > 0", {}});
        return;
    }
    if (book_.contains(cmd.id)) {
        if (cmd.reply) cmd.reply->set_value(OrderResult{false, "duplicate order id", {}});
        return;
    }

    if (wal_) {
        wal_->append_market(cmd.id, cmd.side, cmd.quantity);
    }

    book_.add_market(cmd.id, cmd.side, cmd.quantity, trade_buf_);
    trades_executed_ += trade_buf_.size();

    if (config_.on_trades && !trade_buf_.empty()) {
        config_.on_trades(trade_buf_);
    }

    if (cmd.reply) {
        cmd.reply->set_value(OrderResult{true, {}, trade_buf_});
    }
}

void MatchingEngine::handle(CancelCmd& cmd) {
    ++commands_processed_;

    bool cancelled = false;
    if (book_.contains(cmd.id)) {
        if (wal_) {
            wal_->append_cancel(cmd.id);
        }
        cancelled = book_.cancel(cmd.id);
    }

    if (cmd.reply) {
        cmd.reply->set_value(CancelResult{cancelled});
    }
}

void MatchingEngine::handle(SnapshotCmd& cmd) {
    BookSnapshot snap;
    snap.best_bid       = book_.best_bid();
    snap.best_ask       = book_.best_ask();
    snap.bids           = book_.top_levels(Side::Buy, cmd.max_levels);
    snap.asks           = book_.top_levels(Side::Sell, cmd.max_levels);
    snap.order_count    = book_.order_count();
    snap.last_trade_seq = book_.last_trade_seq();

    if (cmd.reply) {
        cmd.reply->set_value(std::move(snap));
    }
}

void MatchingEngine::handle(OpenOrdersCmd& cmd) {
    auto orders = book_.open_orders(cmd.max_orders);
    if (cmd.reply) {
        cmd.reply->set_value(std::move(orders));
    }
}

void MatchingEngine::handle(StatsCmd& cmd) {
    EngineStats st;
    st.commands_processed = commands_processed_;
    st.trades_executed    = trades_executed_;
    st.last_wal_seq       = wal_ ? wal_->last_seq() : 0;
    st.order_count        = book_.order_count();
    st.queue_depth        = queue_.size();

    if (cmd.reply) {
        cmd.reply->set_value(st);
    }
}

}  // namespace lob
