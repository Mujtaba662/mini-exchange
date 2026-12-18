// Order flow generator (step 4): creates a busy market for the trader to react to.
//
//   ./flow_gen [--host 127.0.0.1] [--port 9000] [--rate 20000] [--seconds 10] [--seed 1]
//
// Sends --rate messages per second: about 65% new limit orders around a drifting mid
// price (mostly passive, some aggressive so trades happen) and 35% cancels of its own
// recent orders. It reads and counts the exchange's replies so they never back up.
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "exchange/args.hpp"
#include "exchange/engine.hpp"
#include "exchange/net.hpp"
#include "exchange/protocol.hpp"

using namespace exch;
using namespace exch::proto;

int main(int argc, char** argv) {
    const Args args(argc, argv);
    const std::string host = args.str("host", "127.0.0.1");
    const auto port = static_cast<std::uint16_t>(args.num("port", 9000));
    const long rate = std::max(1L, args.num("rate", 20000));
    const long seconds = args.num("seconds", 10);
    std::mt19937_64 rng(static_cast<std::uint64_t>(args.num("seed", 1)));

    const int fd = net::tcp_connect(host, port);
    std::printf("flow_gen sending %ld msgs/sec for %ld s\n", rate, seconds);
    std::fflush(stdout);

    FrameReader replies;
    std::vector<std::uint64_t> recent;  // ring of recent client order ids to cancel
    recent.reserve(4096);
    std::uint64_t next_clid = 1, sent = 0, acks = 0, fills = 0, rejects = 0, cancel_acks = 0;
    Price mid = 10000;

    const std::uint64_t interval = 1'000'000'000ull / static_cast<std::uint64_t>(rate);
    const std::uint64_t start = now_ns();
    const std::uint64_t end = start + static_cast<std::uint64_t>(seconds) * 1'000'000'000ull;
    std::uint64_t next_send = start;
    std::string out;

    while (true) {
        const std::uint64_t t = now_ns();
        if (t >= end) break;

        // Send whatever is due (catches up in a small burst if we fell behind).
        out.clear();
        char buf[kMaxMessage];
        int burst = 0;
        while (next_send <= t && burst < 64) {
            if (sent % 1000 == 0) mid = std::max<Price>(100, mid + static_cast<Price>(rng() % 3) - 1);
            if (rng() % 100 < 65 || recent.empty()) {
                auto o = make<NewOrder>();
                o.client_order_id = next_clid++;
                o.side = static_cast<std::uint8_t>(rng() % 2);
                const Price offset = 1 + static_cast<Price>(rng() % 10);
                const bool aggressive = rng() % 10 == 0;
                if (o.side == 0) o.price = aggressive ? mid + 2 : mid - offset;
                else o.price = aggressive ? mid - 2 : mid + offset;
                o.qty = 1 + static_cast<std::uint32_t>(rng() % 100);
                out.append(buf, encode(o, buf));
                // Copy out of the packed struct first: binding a reference to a packed
                // field (push_back takes const&) would be a misaligned access.
                const std::uint64_t clid = o.client_order_id;
                if (recent.size() < 4096) recent.push_back(clid);
                else recent[rng() % recent.size()] = clid;
            } else {
                auto c = make<Cancel>();
                const std::size_t i = rng() % recent.size();
                c.client_order_id = recent[i];
                recent[i] = recent.back();
                recent.pop_back();
                out.append(buf, encode(c, buf));
            }
            ++sent;
            ++burst;
            next_send += interval;
        }
        std::size_t done = 0;
        while (done < out.size()) {
            const long n = net::send_some(fd, out.data() + done, out.size() - done);
            if (n < 0) net::die("send to exchange");
            done += static_cast<std::size_t>(n);
        }

        // Drain replies.
        while (true) {
            const ssize_t n = recv(fd, replies.write_ptr(), replies.write_space(), 0);
            if (n == 0) {
                std::fprintf(stderr, "error: exchange closed the connection\n");
                return 1;
            }
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
                net::die("recv from exchange");
            }
            replies.commit(static_cast<std::size_t>(n));
            MsgType type;
            const char* msg;
            while (replies.next(type, msg) == Peek::Ready) {
                acks += type == MsgType::Ack;
                fills += type == MsgType::Fill;
                rejects += type == MsgType::Reject;  // mostly cancels of orders that already filled
                cancel_acks += type == MsgType::CancelAck;
            }
        }
    }
    const double secs = static_cast<double>(now_ns() - start) / 1e9;
    std::printf("\nflow_gen results\n");
    std::printf("  sent            %llu messages (%.0f/sec)\n", static_cast<unsigned long long>(sent),
                static_cast<double>(sent) / secs);
    std::printf("  replies         %llu acks, %llu fills, %llu cancel acks, %llu rejects\n",
                static_cast<unsigned long long>(acks), static_cast<unsigned long long>(fills),
                static_cast<unsigned long long>(cancel_acks), static_cast<unsigned long long>(rejects));
    close(fd);
    return 0;
}
