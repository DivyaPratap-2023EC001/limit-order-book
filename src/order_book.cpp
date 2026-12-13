#include "lob/order_book.hpp"

#include <algorithm>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace lob {

namespace {

// A market order is a limit order at an extreme price that is never rested.
constexpr Price kMarketBuyPrice  = std::numeric_limits<Price>::max();
constexpr Price kMarketSellPrice = 0;

// Does an incoming order accept a trade at the resting price?
bool crosses(const Order& incoming, Price resting_price) {
    return incoming.side == Side::Buy ? resting_price <= incoming.price
                                      : resting_price >= incoming.price;
}

}  // namespace

// ---------------------------------------------------------------------------
// match(): trade the incoming order against the other side of the book.
//
//   incoming : the new order (its quantity shrinks as it gets filled)
//   opposite : the other side. For a BUY order this is the asks (sellers),
//              for a SELL order this is the bids (buyers)
//   trades   : every trade that happens is added to this list
// ---------------------------------------------------------------------------
template <class BookSide>
void OrderBook::match(Order& incoming, BookSide& opposite, std::vector<Trade>& trades) {
    // Keep going while the incoming order still has quantity left
    // AND there are still orders on the other side.
    while (incoming.quantity > 0 && !opposite.empty()) {

        // The first entry of the map is always the BEST price on that side
        // (lowest ask or highest bid).
        auto best_level_it = opposite.begin();
        const Price level_price = best_level_it->first;
        Level& level = best_level_it->second;   // the queue of orders at that price

        // If even the best price is not acceptable, no other price will be: stop.
        if (!crosses(incoming, level_price)) break;

        // Trade with the orders at this price, oldest first (time priority).
        while (incoming.quantity > 0 && !level.empty()) {
            Order& resting = level.front();   // the oldest order waiting at this price

            // Trade as much as both sides allow.
            const Quantity traded = std::min(incoming.quantity, resting.quantity);

            // Record the trade. The price is the RESTING order's price.
            trades.push_back(Trade{incoming.id, resting.id, level_price, traded});

            incoming.quantity -= traded;
            resting.quantity  -= traded;

            // If the resting order is completely filled, remove it everywhere.
            if (resting.quantity == 0) {
                index_.erase(resting.id);   // so cancel() / contains() no longer see it
                level.pop_front();          // take it out of the queue
            }
        }

        // If nobody is left at this price, remove the empty price level.
        if (level.empty()) {
            opposite.erase(best_level_it);
        }
    }
}

std::vector<Trade> OrderBook::add_limit(OrderId id, Side side, Price price, Quantity quantity) {
    if (quantity == 0) throw std::invalid_argument("quantity must be > 0");
    if (price <= 0)    throw std::invalid_argument("price must be > 0");
    if (index_.count(id)) throw std::invalid_argument("duplicate order id");

    std::vector<Trade> trades;
    Order incoming{id, side, price, quantity};

    if (side == Side::Buy) match(incoming, asks_, trades);
    else                   match(incoming, bids_, trades);

    if (incoming.quantity > 0) rest(incoming);
    return trades;
}

std::vector<Trade> OrderBook::add_market(OrderId id, Side side, Quantity quantity) {
    if (quantity == 0) throw std::invalid_argument("quantity must be > 0");
    if (index_.count(id)) throw std::invalid_argument("duplicate order id");

    std::vector<Trade> trades;
    Order incoming{id, side,
                   side == Side::Buy ? kMarketBuyPrice : kMarketSellPrice,
                   quantity};

    if (side == Side::Buy) match(incoming, asks_, trades);
    else                   match(incoming, bids_, trades);

    return trades;   // unfilled remainder is dropped: market orders never rest
}

void OrderBook::rest(const Order& order) {
    auto place = [&](auto& book_side) {
        Level& level = book_side[order.price];   // creates the level if it is new
        level.push_back(order);
        index_[order.id] = Locator{order.side, order.price, std::prev(level.end())};
    };
    if (order.side == Side::Buy) place(bids_);
    else                         place(asks_);
}

bool OrderBook::cancel(OrderId id) {
    auto found = index_.find(id);
    if (found == index_.end()) return false;

    const Locator loc = found->second;
    auto erase_from = [&](auto& book_side) {
        auto level = book_side.find(loc.price);
        level->second.erase(loc.where);
        if (level->second.empty()) book_side.erase(level);
    };
    if (loc.side == Side::Buy) erase_from(bids_);
    else                       erase_from(asks_);

    index_.erase(found);
    return true;
}

std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

Quantity OrderBook::volume_at(Side side, Price price) const {
    auto sum = [&](const auto& book_side) {
        auto level = book_side.find(price);
        if (level == book_side.end()) return Quantity{0};
        Quantity total = 0;
        for (const Order& o : level->second) total += o.quantity;
        return total;
    };
    return side == Side::Buy ? sum(bids_) : sum(asks_);
}

std::size_t OrderBook::order_count() const { return index_.size(); }

bool OrderBook::contains(OrderId id) const { return index_.count(id) > 0; }

}  // namespace lob