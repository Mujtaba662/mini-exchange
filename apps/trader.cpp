// A trading client (step 4) that measures latency (step 5).
//
//   ./trader [--host 127.0.0.1] [--port 9000] [--md-port 9001] [--seconds 10]
//            [--every 20] [--strict]
//
// It subscribes to the UDP feed and rebuilds the book from it, checking every update
// against the top of book the exchange sends. Every --every market events it reacts:
// if it has no order resting it joins the best bid with a 1-lot buy, otherwise it
// cancels the order it has. That reaction is what gets timed.
//
// Latencies, all from the same machine clock (CLOCK_MONOTONIC):
//   feed latency      exchange send_ns stamp -> datagram read by this process
//   decision          datagram read -> order message built, about to call send()
//                     (pure application time: parse, update book, decide, encode)
//   tick-to-trade     datagram read -> send() returned, order is in the kernel
//                     (decision time plus the cost of the send system call)
//   order round trip  just before send() -> Ack / CancelAck read back from the exchange
//
// Both sockets are polled in a busy loop (no sleeping), like a real low-latency client.
// --strict exits non-zero if the feed had gaps or the rebuilt book ever disagreed.
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <string>
#include <unordered_map>

#include "exchange/args.hpp"
#include "exchange/engine.hpp"
#include "exchange/latency.hpp"
#include "exchange/md_book.hpp"
#include "exchange/net.hpp"
#include "exchange/protocol.hpp"

using namespace exch;
using namespace exch::proto;

int main(int argc, char** argv) {
    const Args args(argc, argv);
    const std::string host = args.str("host", "127.0.0.1");
    const auto port = static_cast<std::uint16_t>(args.num("port", 9000));
    const auto md_port = static_cast<std::uint16_t>(args.num("md-port", 9001));
    const long seconds = args.num("seconds", 10);
    const long every = std::max(1L, args.num("every", 20));

    // Market data: an ephemeral UDP port with a large buffer, subscribed to the exchange.
    const int md_fd = net::udp_socket(0);
    net::set_rcvbuf(md_fd, 8 << 20);
    const sockaddr_in exch_md = net::make_addr(host, md_port);
    const char hello = 'S';
    sendto(md_fd, &hello, 1, 0, reinterpret_cast<const sockaddr*>(&exch_md), sizeof exch_md);

    const int fd = net::tcp_connect(host, port);
    std::printf("trader connected; reacting every %ld market events for %ld s\n", every, seconds);
    std::fflush(stdout);

    MdBook book;
    FrameReader replies;
    LatencyRecorder feed_lat, decide, t2t_new, t2t_cancel, rtt_new, rtt_cancel;

    std::uint64_t next_clid = 1;
    std::uint64_t live_clid = 0;     // our resting order, 0 = none
    bool pending = false;            // an order or cancel is in flight; wait for the reply
    std::uint64_t pending_sent = 0;  // when it was sent
    bool pending_is_cancel = false;
    std::uint64_t events = 0, md_msgs = 0, orders = 0, cancels = 0, acks = 0, fills = 0, rejects = 0;

    const std::uint64_t end = now_ns() + static_cast<std::uint64_t>(seconds) * 1'000'000'000ull;
    char dgram[2048];
    char out[kMaxMessage];

    while (now_ns() < end) {
        // ---- market data ----
        while (true) {
            const ssize_t n = recv(md_fd, dgram, sizeof dgram, 0);
            if (n <= 0) break;
            const std::uint64_t t_rx = now_ns();
            // One datagram can carry several messages back to back (one event's worth).
            bool end_of_event = false;
            std::size_t off = 0;
            MsgType type;
            std::size_t len;
            while (peek(dgram + off, static_cast<std::size_t>(n) - off, type, len) == Peek::Ready) {
                ++md_msgs;
                if (type == MsgType::BookUpdate) {
                    const auto u = decode<BookUpdate>(dgram + off);
                    book.on_seq(u.seq);
                    book.apply(u);
                    feed_lat.add(t_rx - u.send_ns);
                    end_of_event = (u.flags & kEndOfEvent) != 0;
                } else if (type == MsgType::TradePrint) {
                    const auto t = decode<TradePrint>(dgram + off);
                    book.on_seq(t.seq);
                    feed_lat.add(t_rx - t.send_ns);
                }
                off += len;
            }
            if (!end_of_event) continue;

            // ---- strategy: react to every Nth market event ----
            if (++events % static_cast<std::uint64_t>(every) != 0 || pending) continue;
            std::size_t bytes = 0;
            if (live_clid == 0) {
                if (book.best_bid() == 0) continue;
                auto o = make<NewOrder>();
                o.client_order_id = next_clid++;
                o.side = 0;
                o.price = book.best_bid();  // join the bid: passive, rests in the book
                o.qty = 1;
                bytes = encode(o, out);
                live_clid = o.client_order_id;
                pending_is_cancel = false;
            } else {
                auto c = make<Cancel>();
                c.client_order_id = live_clid;
                bytes = encode(c, out);
                pending_is_cancel = true;
            }
            const std::uint64_t t_decided = now_ns();
            if (net::send_some(fd, out, bytes) != static_cast<long>(bytes)) {
                std::fprintf(stderr, "error: could not send order\n");
                return 1;
            }
            const std::uint64_t t_tx = now_ns();
            decide.add(t_decided - t_rx);
            (pending_is_cancel ? t2t_cancel : t2t_new).add(t_tx - t_rx);
            (pending_is_cancel ? cancels : orders) += 1;
            pending = true;
            pending_sent = t_decided;
        }

        // ---- replies from the exchange ----
        const ssize_t n = recv(fd, replies.write_ptr(), replies.write_space(), 0);
        if (n == 0) {
            std::fprintf(stderr, "error: exchange closed the connection\n");
            return 1;
        }
        if (n > 0) {
            const std::uint64_t t_reply = now_ns();
            replies.commit(static_cast<std::size_t>(n));
            MsgType type;
            const char* msg;
            while (replies.next(type, msg) == Peek::Ready) {
                switch (type) {
                    case MsgType::Ack:
                        ++acks;
                        rtt_new.add(t_reply - pending_sent);
                        pending = false;
                        break;
                    case MsgType::CancelAck:
                        rtt_cancel.add(t_reply - pending_sent);
                        live_clid = 0;
                        pending = false;
                        break;
                    case MsgType::Fill: {
                        ++fills;
                        if (decode<Fill>(msg).leaves_qty == 0) live_clid = 0;
                        break;
                    }
                    case MsgType::Reject:
                        // e.g. we cancelled an order that had just been filled
                        ++rejects;
                        if (decode<Reject>(msg).client_order_id == live_clid) live_clid = 0;
                        pending = false;
                        break;
                    default:
                        break;
                }
            }
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            net::die("recv from exchange");
        }
    }

    std::printf("\ntrader results\n");
    std::printf("  market data     %llu messages, %llu sequence gaps, %llu book mismatches\n",
                static_cast<unsigned long long>(md_msgs), static_cast<unsigned long long>(book.gaps()),
                static_cast<unsigned long long>(book.mismatches()));
    std::printf("  orders          %llu new, %llu cancels, %llu acks, %llu fills, %llu rejects\n",
                static_cast<unsigned long long>(orders), static_cast<unsigned long long>(cancels),
                static_cast<unsigned long long>(acks), static_cast<unsigned long long>(fills),
                static_cast<unsigned long long>(rejects));
    std::printf("  book at end     best bid %lld, best ask %lld\n", static_cast<long long>(book.best_bid()),
                static_cast<long long>(book.best_ask()));
    std::printf("latency\n");
    feed_lat.print("feed (exch -> trader)");
    decide.print("decision (in-app)");
    t2t_new.print("tick-to-trade (new)");
    t2t_cancel.print("tick-to-cancel");
    rtt_new.print("order round trip");
    rtt_cancel.print("cancel round trip");
    close(fd);
    close(md_fd);

    if (args.flag("strict") && (book.gaps() > 0 || book.mismatches() > 0 || t2t_new.count() == 0)) {
        std::fprintf(stderr, "strict check failed\n");
        return 1;
    }
    return 0;
}
