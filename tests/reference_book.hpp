#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include "exchange/types.hpp"

// A deliberately slow, obviously-correct order book.
// It keeps every order in one vector and scans the whole thing each time.
// The randomized test runs the same orders through this and the real book
// and requires them to agree on every trade.
class ReferenceBook {
public:
    bool add_limit(exch::OrderId id, exch::Side side, exch::Price price, exch::Qty qty,
                   std::vector<exch::Trade>& trades) {
        if (qty == 0 || price <= 0 || find(id) != orders_.end()) return false;

        while (qty > 0) {
            // Best opposing order: best price first, then earliest arrival.
            auto best = orders_.end();
            for (auto it = orders_.begin(); it != orders_.end(); ++it) {
                if (it->side == side) continue;
                const bool crosses = side == exch::Side::Buy ? it->price <= price : it->price >= price;
                if (!crosses) continue;
                if (best == orders_.end() || better(*it, *best)) best = it;
            }
            if (best == orders_.end()) break;

            const exch::Qty fill = std::min(qty, best->qty);
            trades.push_back({best->id, id, best->price, fill});
            qty -= fill;
            best->qty -= fill;
            if (best->qty == 0) orders_.erase(best);
        }
        if (qty > 0) orders_.push_back({id, side, price, qty, next_seq_++});
        return true;
    }

    bool cancel(exch::OrderId id) {
        auto it = find(id);
        if (it == orders_.end()) return false;
        orders_.erase(it);
        return true;
    }

    std::optional<exch::Price> best_bid() const { return best(exch::Side::Buy); }
    std::optional<exch::Price> best_ask() const { return best(exch::Side::Sell); }

    exch::Qty depth_at(exch::Side side, exch::Price price) const {
        exch::Qty total = 0;
        for (const auto& o : orders_)
            if (o.side == side && o.price == price) total += o.qty;
        return total;
    }

    std::size_t order_count() const { return orders_.size(); }

private:
    struct Order {
        exch::OrderId id;
        exch::Side side;
        exch::Price price;
        exch::Qty qty;
        std::uint64_t seq;  // arrival order
    };

    // Is resting order a ahead of resting order b in the queue? (same side)
    static bool better(const Order& a, const Order& b) {
        if (a.price != b.price) return a.side == exch::Side::Sell ? a.price < b.price : a.price > b.price;
        return a.seq < b.seq;
    }

    std::vector<Order>::iterator find(exch::OrderId id) {
        return std::find_if(orders_.begin(), orders_.end(), [id](const Order& o) { return o.id == id; });
    }

    std::optional<exch::Price> best(exch::Side side) const {
        std::optional<exch::Price> out;
        for (const auto& o : orders_) {
            if (o.side != side) continue;
            if (!out || (side == exch::Side::Buy ? o.price > *out : o.price < *out)) out = o.price;
        }
        return out;
    }

    std::vector<Order> orders_;
    std::uint64_t next_seq_ = 0;
};
