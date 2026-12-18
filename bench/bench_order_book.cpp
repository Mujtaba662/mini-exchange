// Benchmark: how fast is each order book?
//
// Builds a realistic stream of orders ahead of time (so generating them isn't
// part of what gets timed), then times every single operation and reports
// throughput plus latency percentiles.
//
// Runs the same workload through OrderBook (simple std containers) and
// FastOrderBook (flat arrays, bitmap, pool, open-addressing index).
//
// Usage: ./bench [number_of_operations]     (default 2,000,000)
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "exchange/fast_order_book.hpp"
#include "exchange/order_book.hpp"

using namespace exch;
using Clock = std::chrono::steady_clock;

struct Op {
    bool is_cancel;
    OrderId id;
    Side side;
    Price price;
    Qty qty;
};

// 65% new orders priced around a slowly drifting mid price, 35% cancels of
// orders that were sent earlier. Real feeds are cancel-heavy, so this matters.
static std::vector<Op> make_workload(std::size_t n, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::vector<Op> ops;
    ops.reserve(n);
    std::vector<OrderId> sent;
    sent.reserve(n);
    Price mid = 10'000;
    OrderId next_id = 1;

    for (std::size_t i = 0; i < n; ++i) {
        if (i % 1000 == 0) mid += static_cast<Price>(rng() % 3) - 1;  // random walk

        if (rng() % 100 < 65 || sent.empty()) {
            const Side side = rng() % 2 ? Side::Buy : Side::Sell;
            // Mostly passive (away from mid), sometimes aggressive (crosses the spread).
            const Price offset = static_cast<Price>(rng() % 20);
            const bool aggressive = rng() % 10 == 0;
            Price price = side == Side::Buy ? mid - offset : mid + offset;
            if (aggressive) price = side == Side::Buy ? mid + 5 : mid - 5;
            ops.push_back({false, next_id, side, price, 1 + rng() % 100});
            sent.push_back(next_id++);
        } else {
            // Cancel a recent order (may already be filled, which is realistic too).
            const std::size_t window = std::min<std::size_t>(sent.size(), 5000);
            const OrderId id = sent[sent.size() - 1 - rng() % window];
            ops.push_back({true, id, Side::Buy, 0, 0});
        }
    }
    return ops;
}

static double percentile(const std::vector<std::uint32_t>& sorted, double p) {
    const std::size_t i = static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1));
    return sorted[i];
}

template <class Book>
static void run(const char* name, const std::vector<Op>& ops, Book book) {
    const std::size_t n = ops.size();
    std::vector<Trade> trades;
    trades.reserve(1024);
    std::vector<std::uint32_t> lat_ns(n);
    std::uint64_t n_trades = 0, n_adds = 0, n_cancels = 0;

    const auto start = Clock::now();
    for (std::size_t i = 0; i < n; ++i) {
        const Op& op = ops[i];
        const auto t0 = Clock::now();
        if (op.is_cancel) {
            book.cancel(op.id);
        } else {
            trades.clear();
            book.add_limit(op.id, op.side, op.price, op.qty, trades);
        }
        const auto t1 = Clock::now();

        lat_ns[i] = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        if (op.is_cancel) {
            ++n_cancels;
        } else {
            ++n_adds;
            n_trades += trades.size();
        }
    }
    const double total_s = std::chrono::duration<double>(Clock::now() - start).count();

    std::sort(lat_ns.begin(), lat_ns.end());
    std::printf("%s\n", name);
    std::printf("  operations      %zu  (%llu adds, %llu cancels, %llu trades)\n", n,
                static_cast<unsigned long long>(n_adds), static_cast<unsigned long long>(n_cancels),
                static_cast<unsigned long long>(n_trades));
    std::printf("  resting at end  %zu orders\n", book.order_count());
    std::printf("  throughput      %.2f million ops/sec\n", static_cast<double>(n) / total_s / 1e6);
    std::printf("  latency (ns)    p50 %.0f   p99 %.0f   p99.9 %.0f   max %u\n\n", percentile(lat_ns, 0.50),
                percentile(lat_ns, 0.99), percentile(lat_ns, 0.999), lat_ns.back());
}

int main(int argc, char** argv) {
    const std::size_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 2'000'000;
    const auto ops = make_workload(n, 42);

    run("OrderBook (std::map + std::list + std::unordered_map)", ops, OrderBook{});
    // Sized up front for the whole run, like a real exchange would at startup.
    run("FastOrderBook (flat levels + bitmap + pool + open addressing)", ops, FastOrderBook(1 << 17, n));
    std::printf("note: each measurement includes about 20-40 ns of timer overhead.\n");
    std::printf("      Quote p50/p99/p99.9; max is usually the OS pausing the process.\n");
    return 0;
}
