#include "exchange/fast_order_book.hpp"

#include <algorithm>
#include <bit>

namespace exch {

FastOrderBook::FastOrderBook(Price max_price, std::size_t expected_orders)
    : max_price_(max_price),
      bids_(static_cast<std::size_t>(max_price)),
      asks_(static_cast<std::size_t>(max_price)),
      bid_bits_((static_cast<std::size_t>(max_price) + 63) / 64, 0),
      ask_bits_((static_cast<std::size_t>(max_price) + 63) / 64, 0) {
    pool_.reserve(expected_orders);
    std::size_t cap = 16;
    while (cap < expected_orders * 2) cap <<= 1;
    slots_.assign(cap, Slot{0, kNone});
}

// ---------------- order pool ----------------

std::uint32_t FastOrderBook::alloc_node() {
    if (free_head_ != kNone) {
        const std::uint32_t n = free_head_;
        free_head_ = pool_[n].next;
        return n;
    }
    pool_.push_back(Node{});
    return static_cast<std::uint32_t>(pool_.size() - 1);
}

void FastOrderBook::free_node(std::uint32_t n) {
    pool_[n].next = free_head_;
    free_head_ = n;
}

// ---------------- levels ----------------

void FastOrderBook::append(Side s, Price p, std::uint32_t n) {
    Level& L = side_levels(s)[p];
    Node& node = pool_[n];
    node.prev = L.tail;
    node.next = kNone;
    if (L.tail != kNone) {
        pool_[L.tail].next = n;
    } else {
        L.head = n;
        side_bits(s)[p >> 6] |= 1ull << (p & 63);  // level just became non-empty
    }
    L.tail = n;
    L.total += node.qty;

    if (s == Side::Buy) {
        if (best_bid_ == 0 || p > best_bid_) best_bid_ = p;
    } else {
        if (best_ask_ == 0 || p < best_ask_) best_ask_ = p;
    }
}

// Takes an order out of its level, keeps the best prices correct, and frees the node.
void FastOrderBook::unlink(std::uint32_t n) {
    const Node node = pool_[n];
    Level& L = side_levels(node.side)[node.price];
    if (node.prev != kNone) pool_[node.prev].next = node.next; else L.head = node.next;
    if (node.next != kNone) pool_[node.next].prev = node.prev; else L.tail = node.prev;
    L.total -= node.qty;

    if (L.head == kNone) {  // level is now empty
        side_bits(node.side)[node.price >> 6] &= ~(1ull << (node.price & 63));
        if (node.side == Side::Buy && node.price == best_bid_) {
            best_bid_ = next_lower(bid_bits_.data(), node.price - 1);
        } else if (node.side == Side::Sell && node.price == best_ask_) {
            best_ask_ = next_higher(ask_bits_.data(), node.price + 1);
        }
    }
    free_node(n);
    --live_orders_;
}

Price FastOrderBook::next_lower(const std::uint64_t* bits, Price from) const {
    if (from <= 0) return 0;
    std::size_t w = static_cast<std::size_t>(from) >> 6;
    const unsigned b = static_cast<unsigned>(from & 63);
    std::uint64_t word = bits[w] & (b == 63 ? ~0ull : ((1ull << (b + 1)) - 1));
    while (true) {
        if (word) return static_cast<Price>(w * 64 + 63 - static_cast<std::size_t>(std::countl_zero(word)));
        if (w == 0) return 0;
        word = bits[--w];
    }
}

Price FastOrderBook::next_higher(const std::uint64_t* bits, Price from) const {
    if (from >= max_price_) return 0;
    std::size_t w = static_cast<std::size_t>(from) >> 6;
    const std::size_t nwords = (static_cast<std::size_t>(max_price_) + 63) / 64;
    std::uint64_t word = bits[w] & (~0ull << (from & 63));
    while (true) {
        if (word) return static_cast<Price>(w * 64 + static_cast<std::size_t>(std::countr_zero(word)));
        if (++w == nwords) return 0;
        word = bits[w];
    }
}

// ---------------- id index ----------------

std::uint32_t FastOrderBook::find_slot(OrderId id) const {
    const std::size_t mask = slots_.size() - 1;
    for (std::size_t i = hash(id);; i = (i + 1) & mask) {
        const Slot& s = slots_[i];
        if (s.node == kNone) return kNone;
        if (s.id == id) return s.node;
    }
}

void FastOrderBook::index_insert(OrderId id, std::uint32_t node) {
    if ((index_size_ + 1) * 2 > slots_.size()) index_grow();
    const std::size_t mask = slots_.size() - 1;
    std::size_t i = hash(id);
    while (slots_[i].node != kNone) i = (i + 1) & mask;
    slots_[i] = Slot{id, node};
    ++index_size_;
}

void FastOrderBook::index_erase(OrderId id) {
    const std::size_t mask = slots_.size() - 1;
    std::size_t i = hash(id);
    while (slots_[i].id != id || slots_[i].node == kNone) {
        if (slots_[i].node == kNone) return;  // not present
        i = (i + 1) & mask;
    }
    slots_[i].node = kNone;
    --index_size_;
    // Backward-shift deletion: pull later entries of the same probe run into the hole,
    // so lookups never need "deleted" markers.
    std::size_t j = i;
    while (true) {
        j = (j + 1) & mask;
        if (slots_[j].node == kNone) return;
        const std::size_t k = hash(slots_[j].id);
        const bool stays = (i <= j) ? (i < k && k <= j) : (i < k || k <= j);
        if (stays) continue;
        slots_[i] = slots_[j];
        slots_[j].node = kNone;
        i = j;
    }
}

void FastOrderBook::index_grow() {
    std::vector<Slot> old;
    old.swap(slots_);
    slots_.assign(old.size() * 2, Slot{0, kNone});
    index_size_ = 0;
    for (const Slot& s : old) {
        if (s.node != kNone) index_insert(s.id, s.node);
    }
}

// ---------------- public interface ----------------

bool FastOrderBook::add_limit(OrderId id, Side side, Price price, Qty qty,
                              std::vector<Trade>& trades) {
    if (qty == 0 || price <= 0 || price >= max_price_ || contains(id)) return false;

    const bool buy = side == Side::Buy;
    Level* opposite = side_levels(buy ? Side::Sell : Side::Buy);
    while (qty > 0) {
        const Price best = buy ? best_ask_ : best_bid_;
        if (best == 0 || (buy ? best > price : best < price)) break;  // nothing crosses

        Level& L = opposite[best];
        const std::uint32_t n = L.head;  // oldest order at the best price
        Node& resting = pool_[n];
        const Qty fill = std::min(qty, resting.qty);
        trades.push_back({resting.id, id, best, fill});
        qty -= fill;
        resting.qty -= fill;
        L.total -= fill;
        if (resting.qty == 0) {
            index_erase(resting.id);
            unlink(n);  // may move the best price to the next level
        }
    }

    if (qty > 0) {
        const std::uint32_t n = alloc_node();
        Node& node = pool_[n];
        node.id = id;
        node.qty = qty;
        node.price = price;
        node.side = side;
        append(side, price, n);
        index_insert(id, n);
        ++live_orders_;
    }
    return true;
}

bool FastOrderBook::cancel(OrderId id) {
    const std::uint32_t n = find_slot(id);
    if (n == kNone) return false;
    index_erase(id);
    unlink(n);
    return true;
}

std::optional<Price> FastOrderBook::best_bid() const {
    if (best_bid_ == 0) return std::nullopt;
    return best_bid_;
}

std::optional<Price> FastOrderBook::best_ask() const {
    if (best_ask_ == 0) return std::nullopt;
    return best_ask_;
}

Qty FastOrderBook::depth_at(Side side, Price price) const {
    if (price <= 0 || price >= max_price_) return 0;
    return side_levels(side)[price].total;
}

std::vector<std::pair<Price, Qty>> FastOrderBook::levels(Side side, std::size_t max_levels) const {
    std::vector<std::pair<Price, Qty>> out;
    const Level* lv = side_levels(side);
    const std::uint64_t* bits = side_bits(side);
    Price p = side == Side::Buy ? best_bid_ : best_ask_;
    while (p != 0 && out.size() < max_levels) {
        out.emplace_back(p, lv[p].total);
        p = side == Side::Buy ? next_lower(bits, p - 1) : next_higher(bits, p + 1);
    }
    return out;
}

}  // namespace exch
