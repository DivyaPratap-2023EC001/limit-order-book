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
    // Matches against the opposite side first; any unfilled remainder rests in the book.
    // Throws std::invalid_argument for quantity 0, price <= 0, or a duplicate resting id.
    std::vector<Trade> add_limit(OrderId id, Side side, Price price, Quantity quantity);

    // Matches against the opposite side; any unfilled remainder is DISCARDED (never rests).
    std::vector<Trade> add_market(OrderId id, Side side, Quantity quantity);

    // Returns true if the order was resting and has been removed.
    bool cancel(OrderId id);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    Quantity volume_at(Side side, Price price) const;   // total resting quantity at a level

    // The best `max_levels` price levels of one side, best price first.
    // Buy side: highest price first. Sell side: lowest price first.
    std::vector<DepthLevel> top_levels(Side side, std::size_t max_levels) const;

    std::size_t order_count() const;                    // resting orders only
    bool contains(OrderId id) const;
    Sequence last_trade_seq() const;                    // 0 before any trade occurs

private:
    // FIFO queue of orders at one price. std::list iterators stay valid when other
    // elements are inserted or erased.
    using Level = std::list<Order>;

    struct Locator {
        Side            side;
        Price           price;
        Level::iterator where;
    };

    template <class BookSide>
    void match(Order& incoming, BookSide& opposite, std::vector<Trade>& trades);
    void rest(const Order& order);

    // Both maps are ordered so begin() is the BEST price: highest bid, lowest ask.
    std::map<Price, Level, std::greater<Price>> bids_;
    std::map<Price, Level, std::less<Price>>    asks_;
    std::unordered_map<OrderId, Locator>        index_;
    Sequence                                    next_trade_seq_{0};
};

}  // namespace lob
