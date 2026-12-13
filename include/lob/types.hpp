#pragma once

#include <cstdint>

namespace lob {

using OrderId  = std::uint64_t;
using Price    = std::int64_t;   // integer ticks, NEVER floating point
using Quantity = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };

struct Order {
    OrderId  id;
    Side     side;
    Price    price;      // limit price in ticks
    Quantity quantity;   // remaining (unfilled) quantity
};

struct Trade {
    OrderId  taker_id;   // the incoming (aggressing) order
    OrderId  maker_id;   // the resting order it hit
    Price    price;      // always the RESTING order's price
    Quantity quantity;
};

}  // namespace lob
