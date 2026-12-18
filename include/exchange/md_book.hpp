#pragma once
// A market data receiver's copy of the book (step 4).
// It only knows price levels (total quantity per price), not individual orders,
// because that's all the public feed carries.
#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

#include "exchange/protocol.hpp"
#include "exchange/types.hpp"

namespace exch {

class MdBook {
public:
    // Applies one update. Returns false if a sequence number was skipped (a dropped
    // datagram), so the caller knows its copy may be wrong.
    bool on_seq(std::uint64_t seq) {
        const bool in_order = last_seq_ == 0 || seq == last_seq_ + 1;
        if (!in_order) gaps_ += seq > last_seq_ ? seq - last_seq_ - 1 : 0;
        last_seq_ = seq;
        return in_order;
    }

    void apply(const proto::BookUpdate& u) {
        if (u.side == 0) {
            set(bids_, u.price, u.level_qty);
        } else {
            set(asks_, u.price, u.level_qty);
        }
        // The exchange sends its own top of book; once all of an event's updates are in,
        // ours must match it.
        if ((u.flags & proto::kEndOfEvent) && (best_bid() != u.best_bid || best_ask() != u.best_ask)) {
            ++mismatches_;
        }
    }

    Price best_bid() const { return bids_.empty() ? 0 : bids_.begin()->first; }
    Price best_ask() const { return asks_.empty() ? 0 : asks_.begin()->first; }

    std::vector<std::pair<Price, Qty>> levels(bool bids, std::size_t max_levels) const {
        std::vector<std::pair<Price, Qty>> out;
        auto collect = [&](const auto& m) {
            for (const auto& [p, q] : m) {
                if (out.size() == max_levels) break;
                out.emplace_back(p, q);
            }
        };
        if (bids) collect(bids_); else collect(asks_);
        return out;
    }

    std::uint64_t gaps() const { return gaps_; }
    std::uint64_t mismatches() const { return mismatches_; }
    std::uint64_t last_seq() const { return last_seq_; }

private:
    template <class M>
    static void set(M& side, Price p, Qty q) {
        if (q == 0) side.erase(p); else side[p] = q;
    }

    std::map<Price, Qty, std::greater<Price>> bids_;
    std::map<Price, Qty> asks_;
    std::uint64_t last_seq_ = 0;
    std::uint64_t gaps_ = 0;
    std::uint64_t mismatches_ = 0;
};

}  // namespace exch
