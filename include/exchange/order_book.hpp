#pragma once
#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "exchange/types.hpp"

namespace exch {

// A limit order book for one symbol with price-time priority:
//   1. the best price trades first (highest bid, lowest ask)
//   2. at the same price, the order that arrived first trades first
//
// Version 1 uses simple standard containers so it is easy to verify.
// The benchmark in bench/ is the baseline that later optimizations get compared to.
class OrderBook {
public:
    // Adds a limit order. Anything that crosses the other side trades immediately,
    // and whatever is left rests in the book.
    // Fills are appended to `trades` (the caller owns and reuses that vector, so the
    // book never allocates one per order).
    // Returns false and does nothing if the order is invalid:
    // zero quantity, non-positive price, or an id that is already resting.
    bool add_limit(OrderId id, Side side, Price price, Qty qty, std::vector<Trade>& trades);

    // Removes a resting order. Returns false if the id isn't in the book
    // (never existed, already filled, or already cancelled).
    bool cancel(OrderId id);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;

    // Total resting quantity at one price on one side (0 if none).
    Qty depth_at(Side side, Price price) const;

    // Up to `max_levels` (price, total quantity) pairs, best price first.
    std::vector<std::pair<Price, Qty>> levels(Side side, std::size_t max_levels) const;

    std::size_t order_count() const { return index_.size(); }
    bool contains(OrderId id) const { return index_.count(id) != 0; }

private:
    struct Order {
        OrderId id;
        Qty qty;  // remaining quantity
    };

    // All orders at one price, oldest first.
    struct Level {
        std::list<Order> orders;
        Qty total = 0;
    };

    // Bids sorted high to low, asks low to high, so begin() is always the best price.
    using Bids = std::map<Price, Level, std::greater<Price>>;
    using Asks = std::map<Price, Level>;

    // Where a resting order lives, so cancel doesn't have to search for it.
    struct Locator {
        Side side;
        Price price;
        std::list<Order>::iterator it;
    };

    template <class BookSide, class Crosses>
    void match(BookSide& opposite, Crosses crosses, OrderId incoming_id, Qty& qty,
               std::vector<Trade>& trades);

    template <class BookSide>
    void rest(BookSide& same_side, OrderId id, Side side, Price price, Qty qty);

    template <class BookSide>
    void remove(BookSide& book_side, const Locator& loc);

    Bids bids_;
    Asks asks_;
    std::unordered_map<OrderId, Locator> index_;
};

}  // namespace exch
