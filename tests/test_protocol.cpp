// Tests for the wire protocol: sizes, round trips, and TCP-style framing where
// messages arrive split across reads or glued together.
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "exchange/protocol.hpp"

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

// Packed layouts are part of the protocol: if a size changes, old clients break.
static void message_sizes_are_fixed() {
    std::printf("message_sizes_are_fixed\n");
    CHECK(sizeof(Header) == 4);
    CHECK(sizeof(NewOrder) == 4 + 8 + 8 + 4 + 1);
    CHECK(sizeof(Cancel) == 4 + 8);
    CHECK(sizeof(Ack) == 4 + 8 + 8);
    CHECK(sizeof(Reject) == 4 + 8 + 1);
    CHECK(sizeof(Fill) == 4 + 8 + 8 + 4 + 4 + 1);
    CHECK(sizeof(CancelAck) == 4 + 8);
    CHECK(sizeof(BookUpdate) == 4 + 8 + 8 + 8 + 8 + 8 + 8 + 1 + 1);
    CHECK(sizeof(TradePrint) == 4 + 8 + 8 + 8 + 4 + 1);
    CHECK(kMaxMessage >= sizeof(TradePrint));
}

static void round_trip_every_message() {
    std::printf("round_trip_every_message\n");
    char buf[kMaxMessage];

    auto o = make<NewOrder>();
    o.client_order_id = 0x1122334455667788ull;
    o.price = -5;  // the protocol carries it; the exchange rejects it
    o.qty = 4000000000u;
    o.side = 1;
    CHECK(encode(o, buf) == sizeof(NewOrder));
    const auto o2 = decode<NewOrder>(buf);
    CHECK(o2.hdr.type == MsgType::NewOrder && o2.hdr.length == sizeof(NewOrder) && o2.hdr.version == kVersion);
    CHECK(o2.client_order_id == o.client_order_id && o2.price == -5 && o2.qty == 4000000000u && o2.side == 1);

    auto f = make<Fill>();
    f.client_order_id = 7;
    f.price = 10050;
    f.qty = 3;
    f.leaves_qty = 9;
    f.side = 0;
    encode(f, buf);
    const auto f2 = decode<Fill>(buf);
    CHECK(f2.client_order_id == 7 && f2.price == 10050 && f2.qty == 3 && f2.leaves_qty == 9 && f2.side == 0);

    auto b = make<BookUpdate>();
    b.seq = 42;
    b.send_ns = 123456789;
    b.price = 9999;
    b.level_qty = 0;
    b.best_bid = 9998;
    b.best_ask = 10001;
    b.side = 0;
    encode(b, buf);
    const auto b2 = decode<BookUpdate>(buf);
    CHECK(b2.seq == 42 && b2.send_ns == 123456789 && b2.price == 9999 && b2.level_qty == 0 &&
          b2.best_bid == 9998 && b2.best_ask == 10001);

    auto r = make<Reject>();
    r.client_order_id = 9;
    r.reason = RejectReason::UnknownOrder;
    encode(r, buf);
    CHECK(decode<Reject>(buf).reason == RejectReason::UnknownOrder);
}

static void peek_detects_bad_headers() {
    std::printf("peek_detects_bad_headers\n");
    char buf[kMaxMessage];
    MsgType t;
    std::size_t len;

    auto c = make<Cancel>();
    encode(c, buf);
    CHECK(peek(buf, 3, t, len) == Peek::NeedMore);                 // not even a full header
    CHECK(peek(buf, sizeof(Cancel) - 1, t, len) == Peek::NeedMore);
    CHECK(peek(buf, sizeof(Cancel), t, len) == Peek::Ready && t == MsgType::Cancel && len == sizeof(Cancel));

    Header h{static_cast<std::uint16_t>(sizeof(Cancel)), static_cast<MsgType>(99), kVersion};
    std::memcpy(buf, &h, sizeof h);
    CHECK(peek(buf, sizeof(Cancel), t, len) == Peek::Bad);  // unknown type

    h = Header{static_cast<std::uint16_t>(sizeof(Cancel) + 1), MsgType::Cancel, kVersion};
    std::memcpy(buf, &h, sizeof h);
    CHECK(peek(buf, 64, t, len) == Peek::Bad);  // length doesn't match the type

    h = Header{static_cast<std::uint16_t>(sizeof(Cancel)), MsgType::Cancel, 2};
    std::memcpy(buf, &h, sizeof h);
    CHECK(peek(buf, 64, t, len) == Peek::Bad);  // wrong version
}

// Encode a long mixed stream, then feed it to the reader in random-sized chunks.
// Every message must come out whole, in order, unchanged.
static void framing_survives_any_split() {
    std::printf("framing_survives_any_split\n");
    std::mt19937_64 rng(7);
    std::string stream;
    std::vector<std::uint64_t> ids;
    char buf[kMaxMessage];
    for (int i = 0; i < 5000; ++i) {
        const std::uint64_t id = rng();
        ids.push_back(id);
        if (rng() % 2) {
            auto o = make<NewOrder>();
            o.client_order_id = id;
            o.price = static_cast<std::int64_t>(rng() % 100000);
            o.qty = static_cast<std::uint32_t>(rng() % 1000);
            stream.append(buf, encode(o, buf));
        } else {
            auto c = make<Cancel>();
            c.client_order_id = id;
            stream.append(buf, encode(c, buf));
        }
    }

    FrameReader reader;
    std::size_t pos = 0, got = 0;
    while (pos < stream.size() || reader.buffered() > 0) {
        const std::size_t chunk = std::min<std::size_t>(1 + rng() % 70, stream.size() - pos);
        if (chunk > 0) {
            CHECK(reader.append(stream.data() + pos, chunk));
            pos += chunk;
        }
        MsgType t;
        const char* msg;
        Peek p;
        while ((p = reader.next(t, msg)) == Peek::Ready) {
            const std::uint64_t id = t == MsgType::NewOrder ? decode<NewOrder>(msg).client_order_id
                                                            : decode<Cancel>(msg).client_order_id;
            CHECK(got < ids.size() && id == ids[got]);
            ++got;
        }
        CHECK(p == Peek::NeedMore);
        if (chunk == 0 && p == Peek::NeedMore) break;
    }
    CHECK(got == ids.size());
    CHECK(reader.buffered() == 0);
}

int main() {
    message_sizes_are_fixed();
    round_trip_every_message();
    peek_detects_bad_headers();
    framing_survives_any_split();
    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
