#pragma once

#include <cstdint>

namespace lob {

using OrderId  = std::uint64_t;
using Price    = std::int64_t;   // integer ticks, NEVER floating point
using Quantity = std::uint64_t;
using Sequence = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };

struct Order {
    OrderId  id;
    Side     side;
    Price    price;      // limit price in ticks
    Quantity quantity;   // remaining (unfilled) quantity
};

// One row of the order book display: a price and the TOTAL quantity waiting at it.
struct DepthLevel {
    Price    price;
    Quantity quantity;
};

struct Trade {
    OrderId  taker_id;   // the incoming (aggressing) order
    OrderId  maker_id;   // the resting order it hit
    Price    price;      // always the RESTING order's price
    Quantity quantity;
    Sequence seq{0};     // strictly increasing, 1-based per OrderBook
};

}  // namespace lob
