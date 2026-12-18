#include "exchange/order_book.hpp"

#include <algorithm>

namespace exch {

// Trade the incoming order against the other side of the book until it is filled
// or the best remaining price no longer crosses.
template <class BookSide, class Crosses>
void OrderBook::match(BookSide& opposite, Crosses crosses, OrderId incoming_id, Qty& qty,
                      std::vector<Trade>& trades) {
    while (qty > 0 && !opposite.empty()) {
        auto level_it = opposite.begin();  // best price on the other side
        if (!crosses(level_it->first)) break;

        Level& level = level_it->second;
        while (qty > 0 && !level.orders.empty()) {
            Order& resting = level.orders.front();  // oldest order at this price
            const Qty fill = std::min(qty, resting.qty);

            trades.push_back({resting.id, incoming_id, level_it->first, fill});
            qty -= fill;
            resting.qty -= fill;
            level.total -= fill;

            if (resting.qty == 0) {
                index_.erase(resting.id);
                level.orders.pop_front();
            }
        }
        if (level.orders.empty()) opposite.erase(level_it);
    }
}

// Put what's left of an order at the back of the queue for its price.
template <class BookSide>
void OrderBook::rest(BookSide& same_side, OrderId id, Side side, Price price, Qty qty) {
    Level& level = same_side[price];
    level.orders.push_back({id, qty});
    level.total += qty;
    index_.emplace(id, Locator{side, price, std::prev(level.orders.end())});
}

template <class BookSide>
void OrderBook::remove(BookSide& book_side, const Locator& loc) {
    auto level_it = book_side.find(loc.price);
    Level& level = level_it->second;
    level.total -= loc.it->qty;
    level.orders.erase(loc.it);
    if (level.orders.empty()) book_side.erase(level_it);
}

bool OrderBook::add_limit(OrderId id, Side side, Price price, Qty qty,
                          std::vector<Trade>& trades) {
    if (qty == 0 || price <= 0 || index_.count(id) != 0) return false;

    if (side == Side::Buy) {
        // A buy crosses any ask priced at or below its limit.
        match(asks_, [price](Price ask) { return ask <= price; }, id, qty, trades);
        if (qty > 0) rest(bids_, id, side, price, qty);
    } else {
        // A sell crosses any bid priced at or above its limit.
        match(bids_, [price](Price bid) { return bid >= price; }, id, qty, trades);
        if (qty > 0) rest(asks_, id, side, price, qty);
    }
    return true;
}

bool OrderBook::cancel(OrderId id) {
    auto it = index_.find(id);
    if (it == index_.end()) return false;

    if (it->second.side == Side::Buy) {
        remove(bids_, it->second);
    } else {
        remove(asks_, it->second);
    }
    index_.erase(it);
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

Qty OrderBook::depth_at(Side side, Price price) const {
    if (side == Side::Buy) {
        auto it = bids_.find(price);
        return it == bids_.end() ? 0 : it->second.total;
    }
    auto it = asks_.find(price);
    return it == asks_.end() ? 0 : it->second.total;
}

std::vector<std::pair<Price, Qty>> OrderBook::levels(Side side, std::size_t max_levels) const {
    std::vector<std::pair<Price, Qty>> out;
    auto collect = [&](const auto& book_side) {
        for (const auto& [price, level] : book_side) {
            if (out.size() == max_levels) break;
            out.emplace_back(price, level.total);
        }
    };
    if (side == Side::Buy) {
        collect(bids_);
    } else {
        collect(asks_);
    }
    return out;
}

}  // namespace exch
