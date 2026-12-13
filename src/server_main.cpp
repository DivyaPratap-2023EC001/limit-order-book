#include <cstdint>
#include <crow.h>
#include <crow/middlewares/cors.h>

#include "lob/matching_engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

using namespace lob;

namespace {

std::int64_t now_epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

struct TimestampedTrade {
    Trade        trade;
    std::int64_t ts_ms;
};

crow::json::wvalue trade_to_json(const TimestampedTrade& tt) {
    crow::json::wvalue j;
    j["seq"]      = tt.trade.seq;
    j["taker_id"] = tt.trade.taker_id;
    j["maker_id"] = tt.trade.maker_id;
    j["price"]    = tt.trade.price;
    j["quantity"] = tt.trade.quantity;
    j["ts_ms"]    = tt.ts_ms;
    return j;
}

crow::json::wvalue snapshot_to_json(const BookSnapshot& snap) {
    crow::json::wvalue j;
    if (snap.best_bid.has_value()) j["best_bid"] = *snap.best_bid;
    else                           j["best_bid"] = nullptr;

    if (snap.best_ask.has_value()) j["best_ask"] = *snap.best_ask;
    else                           j["best_ask"] = nullptr;

    if (snap.best_bid.has_value() && snap.best_ask.has_value()) {
        j["spread"] = *snap.best_ask - *snap.best_bid;
    } else {
        j["spread"] = nullptr;
    }

    j["order_count"]    = snap.order_count;
    j["last_trade_seq"] = snap.last_trade_seq;

    std::vector<crow::json::wvalue> bids;
    bids.reserve(snap.bids.size());
    for (const auto& lvl : snap.bids) {
        crow::json::wvalue row;
        row["price"]    = lvl.price;
        row["quantity"] = lvl.quantity;
        bids.push_back(std::move(row));
    }
    j["bids"] = std::move(bids);

    std::vector<crow::json::wvalue> asks;
    asks.reserve(snap.asks.size());
    for (const auto& lvl : snap.asks) {
        crow::json::wvalue row;
        row["price"]    = lvl.price;
        row["quantity"] = lvl.quantity;
        asks.push_back(std::move(row));
    }
    j["asks"] = std::move(asks);
    return j;
}

class MetricsCollector {
public:
    MetricsCollector()
        : start_time_(std::chrono::steady_clock::now()),
          latencies_us_(kWindowSize, 0.0) {}

    void record_order(double latency_us) {
        total_orders_.fetch_add(1, std::memory_order_relaxed);
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mu_);
        latencies_us_[write_idx_] = latency_us;
        write_idx_ = (write_idx_ + 1) % kWindowSize;
        if (sample_count_ < kWindowSize) ++sample_count_;

        recent_order_ts_.push_back(now);
        prune_old_locked(now);
    }

    void record_cancel() {
        total_cancels_.fetch_add(1, std::memory_order_relaxed);
    }

    crow::json::wvalue to_json(const EngineStats& st, std::size_t ws_clients) {
        const auto now = std::chrono::steady_clock::now();
        const double uptime_sec =
            std::chrono::duration<double>(now - start_time_).count();

        std::vector<double> samples;
        double ops_per_sec = 0.0;
        {
            std::lock_guard<std::mutex> lock(mu_);
            prune_old_locked(now);
            const double window = std::min(5.0, std::max(0.1, uptime_sec));
            ops_per_sec = static_cast<double>(recent_order_ts_.size()) / window;

            samples.assign(latencies_us_.begin(),
                           latencies_us_.begin() + static_cast<std::ptrdiff_t>(sample_count_));
        }

        double p50 = 0.0, p95 = 0.0, p99 = 0.0;
        if (!samples.empty()) {
            std::sort(samples.begin(), samples.end());
            auto pct = [&](double p) {
                const std::size_t idx = std::min(
                    samples.size() - 1,
                    static_cast<std::size_t>(p * static_cast<double>(samples.size())));
                return samples[idx];
            };
            p50 = pct(0.50);
            p95 = pct(0.95);
            p99 = pct(0.99);
        }

        crow::json::wvalue lat;
        lat["p50"]     = p50;
        lat["p95"]     = p95;
        lat["p99"]     = p99;
        lat["samples"] = samples.size();

        crow::json::wvalue j;
        j["orders_per_sec"]     = ops_per_sec;
        j["total_orders"]       = total_orders_.load(std::memory_order_relaxed);
        j["total_cancels"]      = total_cancels_.load(std::memory_order_relaxed);
        j["commands_processed"] = st.commands_processed;
        j["total_trades"]       = st.trades_executed;
        j["active_orders"]      = st.order_count;
        j["queue_depth"]        = st.queue_depth;
        j["last_wal_seq"]       = st.last_wal_seq;
        j["ws_clients"]         = ws_clients;
        j["uptime_sec"]         = uptime_sec;
        j["latency_us"]         = std::move(lat);
        return j;
    }

private:
    void prune_old_locked(std::chrono::steady_clock::time_point now) {
        const auto cutoff = now - std::chrono::seconds(5);
        while (!recent_order_ts_.empty() && recent_order_ts_.front() < cutoff) {
            recent_order_ts_.pop_front();
        }
    }

    static constexpr std::size_t kWindowSize = 4096;

    std::chrono::steady_clock::time_point              start_time_;
    std::atomic<std::uint64_t>                         total_orders_{0};
    std::atomic<std::uint64_t>                         total_cancels_{0};
    std::mutex                                         mu_;
    std::vector<double>                                latencies_us_;
    std::size_t                                        write_idx_{0};
    std::size_t                                        sample_count_{0};
    std::deque<std::chrono::steady_clock::time_point>  recent_order_ts_;
};

// Keeps all WebSocket JSON serialization and socket sends off the matching thread.
class BroadcastHub {
public:
    BroadcastHub() = default;
    ~BroadcastHub() { stop(); }

    void start(MatchingEngine* engine) {
        engine_ = engine;
        worker_ = std::thread([this] { run(); });
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(q_mu_);
            if (stopping_) return;
            stopping_ = true;
        }
        q_cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    // Called from the single-writer matching thread (O(trades) memcpy, no I/O).
    void publish_trades(const std::vector<Trade>& trades) {
        if (trades.empty()) return;
        const std::int64_t ts = now_epoch_ms();
        {
            std::lock_guard<std::mutex> lock(q_mu_);
            for (const auto& t : trades) {
                pending_trades_.push_back(TimestampedTrade{t, ts});
            }
            book_dirty_ = true;
        }
        q_cv_.notify_one();
    }

    void mark_book_dirty() {
        {
            std::lock_guard<std::mutex> lock(q_mu_);
            book_dirty_ = true;
        }
        q_cv_.notify_one();
    }

    void add_client(crow::websocket::connection* conn, const BookSnapshot& initial_snap) {
        crow::json::wvalue msg = snapshot_to_json(initial_snap);
        msg["type"] = "book";
        const std::string payload = msg.dump();

        std::lock_guard<std::mutex> lock(ws_mu_);
        clients_.insert(conn);
        conn->send_text(payload);
    }

    void remove_client(crow::websocket::connection* conn) {
        std::lock_guard<std::mutex> lock(ws_mu_);
        clients_.erase(conn);
    }

    std::size_t client_count() const {
        std::lock_guard<std::mutex> lock(ws_mu_);
        return clients_.size();
    }

    std::vector<TimestampedTrade> recent_trades(std::size_t limit) const {
        std::lock_guard<std::mutex> lock(tape_mu_);
        std::vector<TimestampedTrade> out;
        const std::size_t n = std::min(limit, tape_.size());
        out.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            out.push_back(tape_[tape_.size() - 1 - i]);  // newest first
        }
        return out;
    }

private:
    void broadcast_text(const std::string& payload) {
        std::lock_guard<std::mutex> lock(ws_mu_);
        for (auto* conn : clients_) {
            conn->send_text(payload);
        }
    }

    void run() {
        auto last_book_push = std::chrono::steady_clock::now() - std::chrono::milliseconds(200);
        std::vector<TimestampedTrade> batch;

        while (true) {
            batch.clear();
            bool need_book = false;

            {
                std::unique_lock<std::mutex> lock(q_mu_);
                q_cv_.wait_for(lock, std::chrono::milliseconds(100), [this] {
                    return stopping_ || !pending_trades_.empty() || book_dirty_;
                });
                if (stopping_ && pending_trades_.empty()) {
                    break;
                }
                while (!pending_trades_.empty()) {
                    batch.push_back(pending_trades_.front());
                    pending_trades_.pop_front();
                }
                const auto now = std::chrono::steady_clock::now();
                if (book_dirty_ && (now - last_book_push >= std::chrono::milliseconds(100))) {
                    book_dirty_ = false;
                    need_book = true;
                    last_book_push = now;
                }
            }

            if (!batch.empty()) {
                {
                    std::lock_guard<std::mutex> lock(tape_mu_);
                    for (const auto& tt : batch) {
                        tape_.push_back(tt);
                        if (tape_.size() > kMaxTapeSize) {
                            tape_.pop_front();
                        }
                    }
                }

                if (client_count() > 0) {
                    crow::json::wvalue msg;
                    msg["type"] = "trades";
                    std::vector<crow::json::wvalue> arr;
                    arr.reserve(batch.size());
                    for (const auto& tt : batch) {
                        arr.push_back(trade_to_json(tt));
                    }
                    msg["trades"] = std::move(arr);
                    broadcast_text(msg.dump());
                }
            }

            if (need_book && engine_ != nullptr && client_count() > 0) {
                try {
                    auto snap = engine_->snapshot(15);
                    crow::json::wvalue msg = snapshot_to_json(snap);
                    msg["type"] = "book";
                    broadcast_text(msg.dump());
                } catch (...) {
                    break;
                }
            }
        }
    }

    static constexpr std::size_t kMaxTapeSize = 200;

    MatchingEngine*               engine_{nullptr};
    std::mutex                    q_mu_;
    std::condition_variable       q_cv_;
    std::deque<TimestampedTrade>  pending_trades_;
    bool                          book_dirty_{false};
    bool                          stopping_{false};
    std::thread                   worker_;

    mutable std::mutex                             ws_mu_;
    std::unordered_set<crow::websocket::connection*> clients_;

    mutable std::mutex            tape_mu_;
    std::deque<TimestampedTrade>  tape_;
};

crow::response json_error(int status, const std::string& msg) {
    crow::json::wvalue j;
    j["error"] = msg;
    return crow::response(status, j);
}

}  // namespace

int main(int argc, char** argv) {
    std::uint16_t port = 8080;
    std::string wal_path = "/tmp/lob_exchange.wal";
    std::size_t http_threads = 4;
    bool fsync_wal = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            port = static_cast<std::uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--wal" && i + 1 < argc) {
            wal_path = argv[++i];
        } else if (arg == "--threads" && i + 1 < argc) {
            http_threads = static_cast<std::size_t>(std::stoul(argv[++i]));
        } else if (arg == "--fsync") {
            fsync_wal = true;
        } else if (arg == "--no-wal") {
            wal_path.clear();
        }
    }

    BroadcastHub hub;
    MetricsCollector metrics;

    MatchingEngineConfig cfg;
    cfg.queue_capacity = 65536;
    cfg.batch_drain_size = 64;
    if (!wal_path.empty()) {
        cfg.wal_path = std::filesystem::path(wal_path);
        cfg.wal_flush_policy = FlushPolicy{FlushMode::EveryRecord, 1, 64 * 1024, fsync_wal};
    }
    cfg.on_trades = [&hub](const std::vector<Trade>& trades) {
        hub.publish_trades(trades);
    };

    MatchingEngine engine(cfg);
    hub.start(&engine);

    const auto replay = engine.replay_stats();
    std::atomic<OrderId> next_order_id{replay.max_order_id + 1};

    std::cout << "[lob_server] listening on 0.0.0.0:" << port
              << " | wal=" << (wal_path.empty() ? "disabled" : wal_path)
              << " | replayed=" << replay.records_replayed
              << " records (trades=" << replay.trades_replayed
              << ", next_order_id=" << next_order_id.load() << ")\n";

    crow::App<crow::CORSHandler> app;
    app.loglevel(crow::LogLevel::Warning);
    auto& cors = app.get_middleware<crow::CORSHandler>();
    cors.global()
        .headers("Content-Type", "Accept")
        .methods(crow::HTTPMethod::GET,
                 crow::HTTPMethod::POST,
                 crow::HTTPMethod::DELETE,
                 crow::HTTPMethod::OPTIONS)
        .origin("*");

    CROW_ROUTE(app, "/health").methods(crow::HTTPMethod::GET)([&]() {
        auto st = engine.stats();
        crow::json::wvalue j;
        j["status"]           = "ok";
        j["replayed_records"] = replay.records_replayed;
        j["active_orders"]    = st.order_count;
        j["last_wal_seq"]     = st.last_wal_seq;
        return crow::response(200, j);
    });

    CROW_ROUTE(app, "/orders").methods(crow::HTTPMethod::POST)([&](const crow::request& req) {
        const auto t0 = std::chrono::steady_clock::now();
        auto body = crow::json::load(req.body);
        if (!body) {
            return json_error(400, "invalid JSON body");
        }

        if (!body.has("side") || body["side"].t() != crow::json::type::String) {
            return json_error(400, "missing or invalid 'side' (expected 'buy' or 'sell')");
        }
        const std::string side_str = body["side"].s();
        Side side;
        if (side_str == "buy" || side_str == "BUY") {
            side = Side::Buy;
        } else if (side_str == "sell" || side_str == "SELL") {
            side = Side::Sell;
        } else {
            return json_error(400, "'side' must be 'buy' or 'sell'");
        }

        std::string type_str = "limit";
        if (body.has("type")) {
            if (body["type"].t() != crow::json::type::String) {
                return json_error(400, "'type' must be 'limit' or 'market'");
            }
            type_str = body["type"].s();
        }
        const bool is_limit  = (type_str == "limit" || type_str == "LIMIT");
        const bool is_market = (type_str == "market" || type_str == "MARKET");
        if (!is_limit && !is_market) {
            return json_error(400, "'type' must be 'limit' or 'market'");
        }

        if (!body.has("quantity") || body["quantity"].t() != crow::json::type::Number) {
            return json_error(400, "missing or invalid 'quantity'");
        }
        const std::int64_t qty_raw = body["quantity"].i();
        if (qty_raw <= 0) {
            return json_error(400, "'quantity' must be > 0");
        }
        const Quantity qty = static_cast<Quantity>(qty_raw);

        Price price = 0;
        if (is_limit) {
            if (!body.has("price") || body["price"].t() != crow::json::type::Number) {
                return json_error(400, "limit order requires integer 'price' > 0");
            }
            price = body["price"].i();
            if (price <= 0) {
                return json_error(400, "'price' must be > 0");
            }
        }

        OrderId id = 0;
        if (body.has("id")) {
            if (body["id"].t() != crow::json::type::Number || body["id"].i() <= 0) {
                return json_error(400, "'id' must be a positive integer");
            }
            id = static_cast<OrderId>(body["id"].i());
            // Keep auto-generator strictly ahead of any client-supplied ID
            OrderId cur = next_order_id.load(std::memory_order_relaxed);
            while (cur <= id && !next_order_id.compare_exchange_weak(cur, id + 1)) {}
        } else {
            id = next_order_id.fetch_add(1, std::memory_order_relaxed);
        }

        OrderResult res = is_limit
            ? engine.submit_limit(id, side, price, qty)
            : engine.submit_market(id, side, qty);

        const auto t1 = std::chrono::steady_clock::now();
        const double lat_us =
            std::chrono::duration<double, std::micro>(t1 - t0).count();
        metrics.record_order(lat_us);

        if (!res.ok) {
            const int code = (res.error == "duplicate order id") ? 409 : 400;
            return json_error(code, res.error);
        }

        hub.mark_book_dirty();

        Quantity filled = 0;
        std::vector<crow::json::wvalue> trades_json;
        trades_json.reserve(res.trades.size());
        const std::int64_t ts = now_epoch_ms();
        for (const auto& t : res.trades) {
            filled += t.quantity;
            trades_json.push_back(trade_to_json(TimestampedTrade{t, ts}));
        }

        crow::json::wvalue out;
        out["order_id"]        = id;
        out["type"]            = is_limit ? "limit" : "market";
        out["side"]            = (side == Side::Buy) ? "buy" : "sell";
        out["price"]           = price;
        out["quantity"]        = qty;
        out["filled_quantity"] = filled;
        out["remaining"]       = qty - filled;
        out["trades"]          = std::move(trades_json);
        return crow::response(201, out);
    });

    CROW_ROUTE(app, "/orders/<uint>").methods(crow::HTTPMethod::DELETE)([&](std::uint64_t id) {
        metrics.record_cancel();
        auto res = engine.submit_cancel(static_cast<OrderId>(id));
        if (!res.cancelled) {
            return json_error(404, "order not found");
        }
        hub.mark_book_dirty();
        crow::json::wvalue out;
        out["order_id"]  = id;
        out["cancelled"] = true;
        return crow::response(200, out);
    });

    CROW_ROUTE(app, "/orders").methods(crow::HTTPMethod::GET)([&](const crow::request& req) {
        std::size_t limit = 100;
        if (const char* q = req.url_params.get("limit")) {
            limit = std::clamp<std::size_t>(std::stoul(q), 1, 500);
        }
        auto orders = engine.open_orders(limit);
        std::vector<crow::json::wvalue> arr;
        arr.reserve(orders.size());
        for (const auto& o : orders) {
            crow::json::wvalue item;
            item["id"]       = o.id;
            item["side"]     = (o.side == Side::Buy) ? "buy" : "sell";
            item["price"]    = o.price;
            item["quantity"] = o.quantity;
            arr.push_back(std::move(item));
        }
        crow::json::wvalue out;
        out["orders"] = std::move(arr);
        return crow::response(200, out);
    });

    CROW_ROUTE(app, "/book").methods(crow::HTTPMethod::GET)([&](const crow::request& req) {
        std::size_t depth = 10;
        if (const char* q = req.url_params.get("depth")) {
            depth = std::clamp<std::size_t>(std::stoul(q), 1, 50);
        }
        return crow::response(200, snapshot_to_json(engine.snapshot(depth)));
    });

    CROW_ROUTE(app, "/trades").methods(crow::HTTPMethod::GET)([&](const crow::request& req) {
        std::size_t limit = 50;
        if (const char* q = req.url_params.get("limit")) {
            limit = std::clamp<std::size_t>(std::stoul(q), 1, 200);
        }
        auto recent = hub.recent_trades(limit);
        std::vector<crow::json::wvalue> arr;
        arr.reserve(recent.size());
        for (const auto& tt : recent) {
            arr.push_back(trade_to_json(tt));
        }
        crow::json::wvalue out;
        out["trades"] = std::move(arr);
        return crow::response(200, out);
    });

    CROW_ROUTE(app, "/metrics").methods(crow::HTTPMethod::GET)([&]() {
        auto st = engine.stats();
        return crow::response(200, metrics.to_json(st, hub.client_count()));
    });

    CROW_WEBSOCKET_ROUTE(app, "/ws")
        .onopen([&](crow::websocket::connection& conn) {
            hub.add_client(&conn, engine.snapshot(15));
        })
        .onclose([&](crow::websocket::connection& conn, const std::string&) {
            hub.remove_client(&conn);
        })
        .onmessage([](crow::websocket::connection&, const std::string&, bool) {});

    app.port(port).concurrency(static_cast<std::uint16_t>(std::max<std::size_t>(1, http_threads))).run();

    hub.stop();
    engine.stop();
    return 0;
}
