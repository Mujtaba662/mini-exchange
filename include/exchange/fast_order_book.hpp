#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "exchange/types.hpp"

namespace exch {

// Same behavior and interface as OrderBook, rebuilt for speed (step 5).
//
// What changed versus OrderBook, and why:
//   * Price levels live in one flat array indexed by price, instead of a std::map.
//     Finding a level is an array lookup, not a tree walk.
//   * A bitmap marks which prices have orders, so finding the next best price after a
//     level empties is a few 64-bit word scans (count-zero instructions), not a search.
//   * Orders live in one preallocated pool (a vector of nodes) and link to each other by
//     32-bit index. No memory allocation per order, and neighbors sit close in memory.
//   * The id -> order index is a flat open-addressing hash table instead of
//     std::unordered_map, which allocates a heap node per entry.
//
// The trade-off: prices must fall in [1, max_price). Real exchanges have price bands too.
// Orders outside the band are rejected like any other invalid order.
class FastOrderBook {
public:
    explicit FastOrderBook(Price max_price = 1 << 17, std::size_t expected_orders = 1 << 16);

    bool add_limit(OrderId id, Side side, Price price, Qty qty, std::vector<Trade>& trades);
    bool cancel(OrderId id);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    Qty depth_at(Side side, Price price) const;
    std::vector<std::pair<Price, Qty>> levels(Side side, std::size_t max_levels) const;

    std::size_t order_count() const { return live_orders_; }
    bool contains(OrderId id) const { return find_slot(id) != kNone; }
    Price max_price() const { return max_price_; }

private:
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;

    struct Node {  // one resting order
        OrderId id;
        Qty qty;
        Price price;
        std::uint32_t prev;
        std::uint32_t next;
        Side side;
    };

    struct Level {  // all orders at one price on one side, oldest first
        std::uint32_t head = kNone;
        std::uint32_t tail = kNone;
        Qty total = 0;
    };

    // ---- order pool ----
    std::uint32_t alloc_node();
    void free_node(std::uint32_t n);

    // ---- levels and bitmap ----
    Level* side_levels(Side s) { return s == Side::Buy ? bids_.data() : asks_.data(); }
    const Level* side_levels(Side s) const { return s == Side::Buy ? bids_.data() : asks_.data(); }
    std::uint64_t* side_bits(Side s) { return s == Side::Buy ? bid_bits_.data() : ask_bits_.data(); }
    const std::uint64_t* side_bits(Side s) const { return s == Side::Buy ? bid_bits_.data() : ask_bits_.data(); }
    void append(Side s, Price p, std::uint32_t n);
    void unlink(std::uint32_t n);
    Price next_lower(const std::uint64_t* bits, Price from) const;   // highest set price <= from, or 0
    Price next_higher(const std::uint64_t* bits, Price from) const;  // lowest set price >= from, or 0

    // ---- id index (open addressing, linear probing, backward-shift delete) ----
    struct Slot {
        OrderId id;
        std::uint32_t node;  // kNone = empty slot
    };
    std::uint32_t find_slot(OrderId id) const;  // returns node index or kNone
    void index_insert(OrderId id, std::uint32_t node);
    void index_erase(OrderId id);
    void index_grow();
    // Exchange-assigned ids are sequential, so the low bits are already well spread, and
    // consecutive orders land in neighboring slots. That keeps the busy part of the table
    // (recent orders, which is where most cancels and fills happen) in cache.
    std::size_t hash(OrderId id) const { return static_cast<std::size_t>(id) & (slots_.size() - 1); }

    Price max_price_;
    std::vector<Level> bids_, asks_;
    std::vector<std::uint64_t> bid_bits_, ask_bits_;
    Price best_bid_ = 0, best_ask_ = 0;  // 0 means the side is empty

    std::vector<Node> pool_;
    std::uint32_t free_head_ = kNone;

    std::vector<Slot> slots_;
    std::size_t index_size_ = 0;

    std::size_t live_orders_ = 0;
};

}  // namespace exch
