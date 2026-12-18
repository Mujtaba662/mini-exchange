// Tests for the order book. No test framework needed: each CHECK that fails
// prints its file and line, and the program exits non-zero if any failed.
#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

#include "exchange/fast_order_book.hpp"
#include "exchange/order_book.hpp"
#include "reference_book.hpp"

using namespace exch;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

#define RUN(test)                                        \
    do {                                                 \
        std::printf("%-46s OrderBook\n", #test);         \
        test<OrderBook>();                               \
        std::printf("%-46s FastOrderBook\n", #test);     \
        test<FastOrderBook>();                           \
    } while (0)

static const Side BUY = Side::Buy, SELL = Side::Sell;

// ---------- basic behavior ----------

template <class Book>
static void order_rests_when_nothing_to_match() {
    Book book;
    std::vector<Trade> trades;
    CHECK(book.add_limit(1, BUY, 100, 10, trades));
    CHECK(trades.empty());
    CHECK(book.best_bid() == 100);
    CHECK(!book.best_ask());
    CHECK(book.depth_at(BUY, 100) == 10);
    CHECK(book.order_count() == 1);
}

template <class Book>
static void no_trade_when_prices_do_not_cross() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, BUY, 99, 10, trades);
    book.add_limit(2, SELL, 101, 10, trades);
    CHECK(trades.empty());
    CHECK(book.best_bid() == 99);
    CHECK(book.best_ask() == 101);
}

template <class Book>
static void full_fill_removes_both_orders() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 100, 10, trades);
    book.add_limit(2, BUY, 100, 10, trades);
    CHECK(trades.size() == 1);
    CHECK((trades[0] == Trade{1, 2, 100, 10}));
    CHECK(book.order_count() == 0);
    CHECK(!book.best_bid());
    CHECK(!book.best_ask());
}

template <class Book>
static void partial_fill_leaves_rest_of_resting_order() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 100, 10, trades);
    book.add_limit(2, BUY, 100, 4, trades);
    CHECK((trades[0] == Trade{1, 2, 100, 4}));
    CHECK(book.depth_at(SELL, 100) == 6);
    CHECK(book.contains(1));
    CHECK(!book.contains(2));
}

template <class Book>
static void leftover_of_incoming_order_rests() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 100, 4, trades);
    book.add_limit(2, BUY, 100, 10, trades);
    CHECK((trades[0] == Trade{1, 2, 100, 4}));
    CHECK(book.best_bid() == 100);
    CHECK(book.depth_at(BUY, 100) == 6);
    CHECK(!book.best_ask());
}

template <class Book>
static void trade_happens_at_resting_price() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 100, 5, trades);
    book.add_limit(2, BUY, 105, 5, trades);  // willing to pay 105, gets 100
    CHECK(trades[0].price == 100);

    trades.clear();
    book.add_limit(3, BUY, 100, 5, trades);
    book.add_limit(4, SELL, 95, 5, trades);  // willing to sell at 95, gets 100
    CHECK(trades[0].price == 100);
}

// ---------- priority ----------

template <class Book>
static void same_price_fills_oldest_first() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 100, 5, trades);
    book.add_limit(2, SELL, 100, 5, trades);
    book.add_limit(3, SELL, 100, 5, trades);
    book.add_limit(4, BUY, 100, 12, trades);
    CHECK(trades.size() == 3);
    CHECK((trades[0] == Trade{1, 4, 100, 5}));
    CHECK((trades[1] == Trade{2, 4, 100, 5}));
    CHECK((trades[2] == Trade{3, 4, 100, 2}));
    CHECK(book.depth_at(SELL, 100) == 3);
}

template <class Book>
static void better_price_fills_first_even_if_newer() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 102, 5, trades);
    book.add_limit(2, SELL, 100, 5, trades);  // newer but cheaper
    book.add_limit(3, BUY, 102, 5, trades);
    CHECK((trades[0] == Trade{2, 3, 100, 5}));

    trades.clear();
    book.add_limit(4, BUY, 98, 5, trades);
    book.add_limit(5, BUY, 99, 5, trades);    // newer but higher
    book.add_limit(6, SELL, 98, 5, trades);
    CHECK((trades[0] == Trade{5, 6, 99, 5}));
}

template <class Book>
static void one_order_can_sweep_several_levels() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 100, 5, trades);
    book.add_limit(2, SELL, 101, 5, trades);
    book.add_limit(3, SELL, 102, 5, trades);
    book.add_limit(4, BUY, 101, 20, trades);  // takes 100 and 101, stops before 102
    CHECK(trades.size() == 2);
    CHECK((trades[0] == Trade{1, 4, 100, 5}));
    CHECK((trades[1] == Trade{2, 4, 101, 5}));
    CHECK(book.best_ask() == 102);
    CHECK(book.best_bid() == 101);
    CHECK(book.depth_at(BUY, 101) == 10);
}

// ---------- cancels ----------

template <class Book>
static void cancel_removes_order() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, BUY, 100, 10, trades);
    book.add_limit(2, BUY, 100, 7, trades);
    CHECK(book.cancel(1));
    CHECK(book.depth_at(BUY, 100) == 7);
    CHECK(!book.contains(1));
    CHECK(book.cancel(2));
    CHECK(!book.best_bid());
}

template <class Book>
static void cancel_unknown_or_repeated_fails() {
    Book book;
    std::vector<Trade> trades;
    CHECK(!book.cancel(42));
    book.add_limit(1, BUY, 100, 10, trades);
    CHECK(book.cancel(1));
    CHECK(!book.cancel(1));
}

template <class Book>
static void cannot_cancel_a_filled_order() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 100, 5, trades);
    book.add_limit(2, BUY, 100, 5, trades);
    CHECK(!book.cancel(1));
    CHECK(!book.cancel(2));
}

template <class Book>
static void cancel_after_partial_fill_removes_remainder() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 100, 10, trades);
    book.add_limit(2, BUY, 100, 4, trades);
    CHECK(book.cancel(1));
    CHECK(book.depth_at(SELL, 100) == 0);
    CHECK(!book.best_ask());
}

template <class Book>
static void cancelled_order_loses_its_place_in_line() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, SELL, 100, 5, trades);
    book.add_limit(2, SELL, 100, 5, trades);
    book.cancel(1);
    book.add_limit(3, BUY, 100, 5, trades);
    CHECK((trades[0] == Trade{2, 3, 100, 5}));
}

// ---------- invalid input ----------

template <class Book>
static void invalid_orders_are_rejected() {
    Book book;
    std::vector<Trade> trades;
    CHECK(!book.add_limit(1, BUY, 100, 0, trades));   // zero quantity
    CHECK(!book.add_limit(1, BUY, 0, 10, trades));    // zero price
    CHECK(!book.add_limit(1, BUY, -5, 10, trades));   // negative price
    CHECK(book.add_limit(1, BUY, 100, 10, trades));
    CHECK(!book.add_limit(1, SELL, 200, 10, trades)); // id already resting
    CHECK(book.order_count() == 1);
    CHECK(trades.empty());
}

template <class Book>
static void levels_are_listed_best_first() {
    Book book;
    std::vector<Trade> trades;
    book.add_limit(1, BUY, 98, 1, trades);
    book.add_limit(2, BUY, 100, 2, trades);
    book.add_limit(3, BUY, 99, 3, trades);
    book.add_limit(4, SELL, 103, 4, trades);
    book.add_limit(5, SELL, 101, 5, trades);
    auto bids = book.levels(BUY, 2);
    auto asks = book.levels(SELL, 10);
    CHECK(bids.size() == 2);
    CHECK(bids[0].first == 100 && bids[0].second == 2);
    CHECK(bids[1].first == 99 && bids[1].second == 3);
    CHECK(asks.size() == 2);
    CHECK(asks[0].first == 101 && asks[1].first == 103);
}

// ---------- randomized test against the reference ----------

// Feed the same random stream of orders and cancels to the real book and the slow
// reference book. After every single operation they must agree on the result, the
// trades, the best prices, and the number of resting orders.
template <class Book>
static void fuzz_one_seed(std::uint64_t seed, int ops) {
    std::mt19937_64 rng(seed);
    Book book;
    ReferenceBook ref;
    std::vector<Trade> t_book, t_ref;
    std::vector<OrderId> ids;  // every id ever used, so cancels hit live, dead, and unknown ids
    OrderId next_id = 1;

    for (int i = 0; i < ops; ++i) {
        t_book.clear();
        t_ref.clear();
        const auto roll = rng() % 100;

        if (roll < 65) {
            // New order in a narrow price band so orders cross often.
            const Side side = rng() % 2 ? BUY : SELL;
            const Price price = 95 + static_cast<Price>(rng() % 11);
            const Qty qty = rng() % 20;                       // sometimes 0, which must be rejected
            const OrderId id = (rng() % 50 == 0 && !ids.empty())
                                   ? ids[rng() % ids.size()]  // sometimes reuse an id
                                   : next_id++;
            const bool a = book.add_limit(id, side, price, qty, t_book);
            const bool b = ref.add_limit(id, side, price, qty, t_ref);
            CHECK(a == b);
            if (a) ids.push_back(id);
        } else if (!ids.empty()) {
            const OrderId id = rng() % 20 == 0 ? next_id + 1000 : ids[rng() % ids.size()];
            CHECK(book.cancel(id) == ref.cancel(id));
        }

        CHECK(t_book == t_ref);
        CHECK(book.best_bid() == ref.best_bid());
        CHECK(book.best_ask() == ref.best_ask());
        CHECK(book.order_count() == ref.order_count());
        if (i % 64 == 0) {
            const Price p = 95 + static_cast<Price>(rng() % 11);
            CHECK(book.depth_at(BUY, p) == ref.depth_at(BUY, p));
            CHECK(book.depth_at(SELL, p) == ref.depth_at(SELL, p));
        }
        if (g_failures > 20) return;  // don't flood the screen
    }
}

template <class Book>
static void matches_reference_on_random_orders() {
    for (std::uint64_t seed = 1; seed <= 20; ++seed) fuzz_one_seed<Book>(seed, 20000);
}

// ---------- extra checks for FastOrderBook's data structures ----------

// Wide prices (crossing many 64-bit bitmap words) and a tiny starting index, so the
// hash table has to grow many times and deletions shift long probe runs.
static void fast_book_wide_prices_and_index_growth() {
    for (std::uint64_t seed = 100; seed < 106; ++seed) {
        std::mt19937_64 rng(seed);
        FastOrderBook book(4096, 4);
        ReferenceBook ref;
        std::vector<Trade> t_book, t_ref;
        std::vector<OrderId> ids;
        OrderId next_id = 1;
        Price mid = 2000;
        for (int i = 0; i < 30000; ++i) {
            t_book.clear();
            t_ref.clear();
            if (i % 200 == 0) mid = std::clamp<Price>(mid + static_cast<Price>(rng() % 201) - 100, 300, 3700);
            if (rng() % 100 < 70 || ids.empty()) {
                const Side side = rng() % 2 ? BUY : SELL;
                const Price price = mid + static_cast<Price>(rng() % 257) - 128;
                const Qty qty = 1 + rng() % 30;
                const OrderId id = next_id++ * 7919;  // spread-out ids
                CHECK(book.add_limit(id, side, price, qty, t_book) == ref.add_limit(id, side, price, qty, t_ref));
                ids.push_back(id);
            } else {
                const OrderId id = ids[rng() % ids.size()];
                CHECK(book.cancel(id) == ref.cancel(id));
            }
            CHECK(t_book == t_ref);
            CHECK(book.best_bid() == ref.best_bid());
            CHECK(book.best_ask() == ref.best_ask());
            CHECK(book.order_count() == ref.order_count());
            if (g_failures > 20) return;
        }
        // Walk every level on both sides and compare depth with the reference.
        for (const Side s : {BUY, SELL}) {
            for (const auto& [price, qty] : book.levels(s, 100000)) CHECK(ref.depth_at(s, price) == qty);
        }
    }
}

static void fast_book_rejects_prices_outside_its_band() {
    FastOrderBook book(1000);
    std::vector<Trade> trades;
    CHECK(!book.add_limit(1, BUY, 1000, 5, trades));
    CHECK(!book.add_limit(2, BUY, 0, 5, trades));
    CHECK(book.add_limit(3, BUY, 999, 5, trades));
    CHECK(book.add_limit(4, SELL, 1, 5, trades));  // crosses the 999 bid
    CHECK(trades.size() == 1 && trades[0] == (Trade{3, 4, 999, 5}));
    CHECK(book.order_count() == 0);
}

// Bitmap word edges: prices 63, 64, 127, 128 sit on both sides of a word boundary.
static void fast_book_handles_bitmap_word_edges() {
    FastOrderBook book(1000);
    std::vector<Trade> trades;
    for (Price p : {63, 64, 127, 128, 1, 999}) book.add_limit(static_cast<OrderId>(p), BUY, p, 1, trades);
    std::vector<Price> seen;
    for (const auto& lv : book.levels(BUY, 10)) seen.push_back(lv.first);
    CHECK((seen == std::vector<Price>{999, 128, 127, 64, 63, 1}));
    book.cancel(999);
    book.cancel(128);
    CHECK(book.best_bid() == 127);
    book.cancel(127);
    book.cancel(64);
    CHECK(book.best_bid() == 63);
}

int main() {
    RUN(order_rests_when_nothing_to_match);
    RUN(no_trade_when_prices_do_not_cross);
    RUN(full_fill_removes_both_orders);
    RUN(partial_fill_leaves_rest_of_resting_order);
    RUN(leftover_of_incoming_order_rests);
    RUN(trade_happens_at_resting_price);
    RUN(same_price_fills_oldest_first);
    RUN(better_price_fills_first_even_if_newer);
    RUN(one_order_can_sweep_several_levels);
    RUN(cancel_removes_order);
    RUN(cancel_unknown_or_repeated_fails);
    RUN(cannot_cancel_a_filled_order);
    RUN(cancel_after_partial_fill_removes_remainder);
    RUN(cancelled_order_loses_its_place_in_line);
    RUN(invalid_orders_are_rejected);
    RUN(levels_are_listed_best_first);
    RUN(matches_reference_on_random_orders);
    std::printf("fast_book_wide_prices_and_index_growth\n");
    fast_book_wide_prices_and_index_growth();
    std::printf("fast_book_rejects_prices_outside_its_band\n");
    fast_book_rejects_prices_outside_its_band();
    std::printf("fast_book_handles_bitmap_word_edges\n");
    fast_book_handles_bitmap_word_edges();

    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
