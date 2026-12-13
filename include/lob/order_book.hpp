#pragma once

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "lob/types.hpp"

namespace lob {

class OrderBook {
public:
    // Convenience overloads returning trades by value.
    std::vector<Trade> add_limit(OrderId id, Side side, Price price, Quantity quantity);
    std::vector<Trade> add_market(OrderId id, Side side, Quantity quantity);

    // Zero-allocation hot-path overloads: clears and populates caller-owned buffer.
    void add_limit(OrderId id, Side side, Price price, Quantity quantity,
                   std::vector<Trade>& out_trades);
    void add_market(OrderId id, Side side, Quantity quantity,
                    std::vector<Trade>& out_trades);

    // Amortized O(1): removes the resting order directly via stored map + list iterators.
    bool cancel(OrderId id);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    Quantity volume_at(Side side, Price price) const;

    std::vector<DepthLevel> top_levels(Side side, std::size_t max_levels) const;
    std::vector<Order> open_orders(std::size_t max_orders = 100) const;

    std::size_t order_count() const;
    bool contains(OrderId id) const;
    Sequence last_trade_seq() const;

private:
    using Level  = std::list<Order>;
    using BidMap = std::map<Price, Level, std::greater<Price>>;
    using AskMap = std::map<Price, Level, std::less<Price>>;

    // Both std::map and std::list guarantee iterator stability across unrelated inserts/erases.
    // Side acts as the discriminator for the union (24 bytes total, zero variant overhead).
    struct Locator {
        struct BuyTag {};
        struct SellTag {};

        Side side;
        union {
            BidMap::iterator bid_it;
            AskMap::iterator ask_it;
        };
        Level::iterator where;

        Locator(BuyTag, BidMap::iterator lvl, Level::iterator ord) noexcept
            : side(Side::Buy), bid_it(lvl), where(ord) {}
        Locator(SellTag, AskMap::iterator lvl, Level::iterator ord) noexcept
            : side(Side::Sell), ask_it(lvl), where(ord) {}
    };

    template <class BookSide>
    void match(Order& incoming, BookSide& opposite, std::vector<Trade>& trades);
    void rest(const Order& order);

    BidMap                               bids_;
    AskMap                               asks_;
    std::unordered_map<OrderId, Locator> index_;
    Sequence                             next_trade_seq_{0};
};

}  // namespace lob
