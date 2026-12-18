// Tests for the engine: what each session receives, what the market data feed says,
// and a randomized check that a feed-only receiver ends up with the exchange's exact book.
#include <cstdio>
#include <random>
#include <vector>

#include "exchange/engine.hpp"
#include "exchange/md_book.hpp"

using namespace exch;
using namespace exch::proto;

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

struct Out {
    SessionId session;  // 0 = market data
    MsgType type;
    std::vector<char> bytes;
    template <class M> M as() const { return decode<M>(bytes.data()); }
};

class Recorder : public EngineSink {
public:
    void to_session(SessionId s, const char* d, std::size_t n) override { add(s, d, n); }
    void market_data(const char* d, std::size_t n) override { add(0, d, n); }
    std::vector<Out> out;
    void clear() { out.clear(); }
    std::size_t count(SessionId s, MsgType t) const {
        std::size_t c = 0;
        for (const auto& o : out) c += o.session == s && o.type == t;
        return c;
    }
    const Out& first(SessionId s, MsgType t) const {
        for (const auto& o : out) if (o.session == s && o.type == t) return o;
        static Out none{};
        return none;
    }

private:
    void add(SessionId s, const char* d, std::size_t n) {
        Header h;
        std::memcpy(&h, d, sizeof h);
        out.push_back({s, h.type, std::vector<char>(d, d + n)});
    }
};

static void send_new(Engine& e, SessionId s, std::uint64_t clid, bool buy, Price px, std::uint32_t qty) {
    auto m = make<NewOrder>();
    m.client_order_id = clid;
    m.side = buy ? 0 : 1;
    m.price = px;
    m.qty = qty;
    e.on_message(s, MsgType::NewOrder, reinterpret_cast<const char*>(&m));
}

static void send_cancel(Engine& e, SessionId s, std::uint64_t clid) {
    auto m = make<Cancel>();
    m.client_order_id = clid;
    e.on_message(s, MsgType::Cancel, reinterpret_cast<const char*>(&m));
}

static void resting_order_is_acked_and_published() {
    std::printf("resting_order_is_acked_and_published\n");
    Recorder r;
    Engine e(r);
    send_new(e, 1, 11, true, 100, 10);
    CHECK(r.out.size() == 2);
    CHECK(r.count(1, MsgType::Ack) == 1);
    CHECK(r.first(1, MsgType::Ack).as<Ack>().client_order_id == 11);
    const auto u = r.first(0, MsgType::BookUpdate).as<BookUpdate>();
    CHECK(u.seq == 1 && u.price == 100 && u.level_qty == 10 && u.side == 0);
    CHECK(u.best_bid == 100 && u.best_ask == 0);
}

static void cross_sends_fills_to_both_sides() {
    std::printf("cross_sends_fills_to_both_sides\n");
    Recorder r;
    Engine e(r);
    send_new(e, 1, 11, true, 100, 10);  // session 1 bids 10 @ 100
    r.clear();
    send_new(e, 2, 22, false, 99, 4);   // session 2 sells 4 @ 99 -> trades at 100
    CHECK(r.count(2, MsgType::Ack) == 1);
    const auto f1 = r.first(1, MsgType::Fill).as<Fill>();
    const auto f2 = r.first(2, MsgType::Fill).as<Fill>();
    CHECK(f1.client_order_id == 11 && f1.price == 100 && f1.qty == 4 && f1.leaves_qty == 6 && f1.side == 0);
    CHECK(f2.client_order_id == 22 && f2.price == 100 && f2.qty == 4 && f2.leaves_qty == 0 && f2.side == 1);
    const auto t = r.first(0, MsgType::TradePrint).as<TradePrint>();
    CHECK(t.price == 100 && t.qty == 4 && t.aggressor_side == 1);
    const auto u = r.first(0, MsgType::BookUpdate).as<BookUpdate>();
    CHECK(u.price == 100 && u.level_qty == 6 && u.best_bid == 100);
    CHECK(t.seq + 1 == u.seq);  // trade first, then the level change, no gap
}

static void cancels_and_rejects() {
    std::printf("cancels_and_rejects\n");
    Recorder r;
    Engine e(r);
    send_cancel(e, 1, 5);
    CHECK(r.first(1, MsgType::Reject).as<Reject>().reason == RejectReason::UnknownOrder);

    r.clear();
    send_new(e, 1, 5, true, 0, 1);
    CHECK(r.first(1, MsgType::Reject).as<Reject>().reason == RejectReason::InvalidOrder);
    r.clear();
    send_new(e, 1, 5, true, 100, 0);
    CHECK(r.first(1, MsgType::Reject).as<Reject>().reason == RejectReason::InvalidOrder);
    r.clear();
    send_new(e, 1, 5, true, 1 << 18, 1);  // above the price band
    CHECK(r.first(1, MsgType::Reject).as<Reject>().reason == RejectReason::InvalidOrder);

    r.clear();
    send_new(e, 1, 5, true, 100, 3);
    send_new(e, 1, 5, true, 101, 3);  // same live client id
    CHECK(r.first(1, MsgType::Reject).as<Reject>().reason == RejectReason::DuplicateId);
    send_new(e, 2, 5, true, 101, 3);  // another session may use the same number
    CHECK(r.count(2, MsgType::Ack) == 1);

    r.clear();
    send_cancel(e, 1, 5);
    CHECK(r.count(1, MsgType::CancelAck) == 1);
    const auto u = r.first(0, MsgType::BookUpdate).as<BookUpdate>();
    CHECK(u.price == 100 && u.level_qty == 0 && u.best_bid == 101);
    CHECK(e.book().order_count() == 1);

    // Clients may not send exchange-side messages.
    auto a = make<Ack>();
    CHECK(!e.on_message(1, MsgType::Ack, reinterpret_cast<const char*>(&a)));
}

static void disconnect_cancels_resting_orders() {
    std::printf("disconnect_cancels_resting_orders\n");
    Recorder r;
    Engine e(r);
    send_new(e, 1, 1, true, 100, 5);
    send_new(e, 1, 2, false, 105, 5);
    send_new(e, 2, 1, true, 99, 5);
    r.clear();
    e.on_disconnect(1);
    CHECK(e.book().order_count() == 1);
    CHECK(e.book().best_bid() == 99 && !e.book().best_ask());
    CHECK(r.count(0, MsgType::BookUpdate) == 2);
}

// Random traffic from several sessions. A receiver that only sees the market data
// must end with the same levels as the exchange, with no sequence gaps and no
// top-of-book mismatches along the way.
static void feed_rebuilds_the_exact_book() {
    std::printf("feed_rebuilds_the_exact_book\n");
    class FeedOnly : public EngineSink {
    public:
        void to_session(SessionId, const char*, std::size_t) override {}
        void market_data(const char* d, std::size_t) override {
            Header h;
            std::memcpy(&h, d, sizeof h);
            if (h.type == MsgType::BookUpdate) {
                const auto u = decode<BookUpdate>(d);
                book.on_seq(u.seq);
                book.apply(u);
            } else {
                book.on_seq(decode<TradePrint>(d).seq);
            }
        }
        MdBook book;
    } feed;
    Engine e(feed);
    std::mt19937_64 rng(3);
    std::uint64_t clid[4] = {0, 0, 0, 0};
    for (int i = 0; i < 200000; ++i) {
        const SessionId s = 1 + static_cast<SessionId>(rng() % 3);
        const auto roll = rng() % 100;
        if (roll < 60) {
            send_new(e, s, ++clid[s], rng() % 2, 10000 + static_cast<Price>(rng() % 41) - 20,
                     1 + static_cast<std::uint32_t>(rng() % 50));
        } else if (roll < 99) {
            if (clid[s]) send_cancel(e, s, 1 + rng() % clid[s]);
        } else {
            e.on_disconnect(s);
        }
    }
    CHECK(feed.book.gaps() == 0);
    CHECK(feed.book.mismatches() == 0);
    CHECK(feed.book.last_seq() == e.md_seq());
    CHECK(feed.book.levels(true, 1000) == e.book().levels(Side::Buy, 1000));
    CHECK(feed.book.levels(false, 1000) == e.book().levels(Side::Sell, 1000));
    std::printf("  %llu market data messages, %llu trades\n",
                static_cast<unsigned long long>(e.md_seq()),
                static_cast<unsigned long long>(e.stats().trades));
}

int main() {
    resting_order_is_acked_and_published();
    cross_sends_fills_to_both_sides();
    cancels_and_rejects();
    disconnect_cancels_resting_orders();
    feed_rebuilds_the_exact_book();
    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
