#include "lob/order_book.hpp"

#include <algorithm>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace lob {

namespace {

constexpr Price kMarketBuyPrice  = std::numeric_limits<Price>::max();
constexpr Price kMarketSellPrice = 0;

bool crosses(const Order& incoming, Price resting_price) {
    return incoming.side == Side::Buy ? resting_price <= incoming.price
                                      : resting_price >= incoming.price;
}

}  // namespace

template <class BookSide>
void OrderBook::match(Order& incoming, BookSide& opposite, std::vector<Trade>& trades) {
    while (incoming.quantity > 0 && !opposite.empty()) {
        auto best_level_it = opposite.begin();
        const Price level_price = best_level_it->first;
        Level& level = best_level_it->second;

        if (!crosses(incoming, level_price)) break;

        while (incoming.quantity > 0 && !level.empty()) {
            Order& resting = level.front();
            const Quantity traded = std::min(incoming.quantity, resting.quantity);

            trades.push_back(Trade{
                incoming.id,
                resting.id,
                level_price,
                traded,
                ++next_trade_seq_,
            });

            incoming.quantity -= traded;
            resting.quantity  -= traded;

            if (resting.quantity == 0) {
                index_.erase(resting.id);
                level.pop_front();
            }
        }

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

    return trades;
}

void OrderBook::rest(const Order& order) {
    auto place = [&](auto& book_side) {
        Level& level = book_side[order.price];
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

std::vector<DepthLevel> OrderBook::top_levels(Side side, std::size_t max_levels) const {
    auto collect = [&](const auto& book_side) {
        std::vector<DepthLevel> rows;
        for (const auto& [price, level] : book_side) {
            if (rows.size() == max_levels) break;
            Quantity total = 0;
            for (const Order& order : level) total += order.quantity;
            rows.push_back(DepthLevel{price, total});
        }
        return rows;
    };
    return side == Side::Buy ? collect(bids_) : collect(asks_);
}

std::size_t OrderBook::order_count() const { return index_.size(); }

bool OrderBook::contains(OrderId id) const { return index_.count(id) > 0; }

Sequence OrderBook::last_trade_seq() const { return next_trade_seq_; }

}  // namespace lob
