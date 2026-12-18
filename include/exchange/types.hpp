#pragma once
#include <cstdint>

namespace exch {

using OrderId = std::uint64_t;

// Prices are whole numbers of ticks (for example cents), never floating point.
// Floats can't represent 0.10 exactly, and an exchange can't afford rounding.
using Price = std::int64_t;

using Qty = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };

// One fill between an order already in the book (resting) and a new one (incoming).
// The trade always happens at the resting order's price.
struct Trade {
    OrderId resting_id;
    OrderId incoming_id;
    Price price;
    Qty qty;

    bool operator==(const Trade&) const = default;
};

}  // namespace exch
