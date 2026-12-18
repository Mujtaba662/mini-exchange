// The exchange (step 3): epoll event loop, TCP order entry, UDP market data.
//
//   ./exchange_server [--port 9000] [--md-port 9001] [--spin] [--no-batch] [--md-first]
//
// Order entry: clients connect over TCP and send NewOrder / Cancel. Replies go back on
// the same connection. TCP_NODELAY is on so small replies aren't held back.
//
// Market data: BookUpdate and TradePrint messages go out over UDP to each subscriber.
// A receiver subscribes by sending any datagram to --md-port from the socket it wants
// the feed on. By default all the messages caused by one incoming order are packed into
// one datagram (like real exchange feeds), so it costs one sendto() instead of several.
// --no-batch sends one datagram per message, for comparison.
//
// After each order the exchange writes the sender's private reply (Ack/Fill) first and
// then the public market data. --md-first reverses that, for comparison.
//
// --spin makes epoll_wait return immediately instead of sleeping, trading a full CPU
// core for lower latency (how real trading systems run).
#include <arpa/inet.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "exchange/args.hpp"
#include "exchange/engine.hpp"
#include "exchange/latency.hpp"
#include "exchange/net.hpp"
#include "exchange/protocol.hpp"

using namespace exch;

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

struct Connection {
    int fd;
    SessionId session;
    proto::FrameReader in;
    std::string out;      // bytes waiting to be written
    bool want_write = false;
    bool dirty = false;   // has new output since the last flush
};

constexpr std::size_t kMaxQueuedOutput = 64u << 20;  // a client this far behind gets dropped

class Server : public EngineSink {
public:
    Server(std::uint16_t port, std::uint16_t md_port, bool spin, bool batch, bool reply_first)
        : engine_(*this), spin_(spin), batch_(batch), reply_first_(reply_first) {
        listen_fd_ = net::tcp_listen(port);
        md_fd_ = net::udp_socket(md_port);
        epfd_ = epoll_create1(0);
        if (epfd_ < 0) net::die("epoll_create1");
        add(listen_fd_, EPOLLIN, kListenTag);
        add(md_fd_, EPOLLIN, kMdTag);
        std::printf("exchange listening: orders on TCP %u, market data subscriptions on UDP %u%s%s\n", port,
                    md_port, spin ? " (spinning)" : "", batch ? "" : " (one datagram per message)");
        std::fflush(stdout);
    }

    void run() {
        epoll_event events[64];
        while (!g_stop) {
            const int n = epoll_wait(epfd_, events, 64, spin_ ? 0 : 100);
            if (n < 0) {
                if (errno == EINTR) continue;
                net::die("epoll_wait");
            }
            for (int i = 0; i < n; ++i) {
                const std::uint64_t tag = events[i].data.u64;
                if (tag == kListenTag) {
                    accept_all();
                } else if (tag == kMdTag) {
                    read_subscriptions();
                } else {
                    on_client_event(static_cast<SessionId>(tag), events[i].events);
                }
            }
            flush_dirty();
        }
        print_stats();
    }

    // ---- EngineSink ----
    void to_session(SessionId s, const char* data, std::size_t len) override {
        auto it = conns_.find(s);
        if (it == conns_.end()) return;  // session already gone
        Connection& c = *it->second;
        c.out.append(data, len);
        if (!c.dirty) {
            c.dirty = true;
            dirty_.push_back(s);
        }
    }

    void market_data(const char* data, std::size_t len) override {
        if (md_len_ + len > kMaxDatagram) flush_md();
        std::memcpy(md_buf_ + md_len_, data, len);
        md_len_ += len;
        ++md_sent_;
        if (!batch_) flush_md();
    }

private:
    static constexpr std::size_t kMaxDatagram = 1400;  // fits a normal 1500-byte Ethernet frame
    static constexpr std::uint64_t kListenTag = 0xFFFFFFFF00000001ull;

    // Sends the queued market data as one datagram to every subscriber. UDP never waits:
    // if a receiver's buffer is full the datagram is dropped and it sees a sequence gap.
    void flush_md() {
        if (md_len_ == 0) return;
        for (const sockaddr_in& sub : subscribers_) {
            sendto(md_fd_, md_buf_, md_len_, 0, reinterpret_cast<const sockaddr*>(&sub), sizeof sub);
        }
        md_len_ = 0;
        ++md_datagrams_;
    }
    static constexpr std::uint64_t kMdTag = 0xFFFFFFFF00000002ull;

    void add(int fd, std::uint32_t events, std::uint64_t tag) {
        epoll_event ev{};
        ev.events = events;
        ev.data.u64 = tag;
        if (epoll_ctl(epfd_, EPOLL_CTL_ADD, fd, &ev) < 0) net::die("epoll_ctl ADD");
    }

    void modify(const Connection& c) {
        epoll_event ev{};
        ev.events = EPOLLIN | (c.want_write ? EPOLLOUT : 0u);
        ev.data.u64 = c.session;
        epoll_ctl(epfd_, EPOLL_CTL_MOD, c.fd, &ev);
    }

    void accept_all() {
        while (true) {
            const int fd = accept(listen_fd_, nullptr, nullptr);
            if (fd < 0) return;  // EAGAIN: no more pending connections
            net::set_nonblocking(fd);
            net::set_nodelay(fd);
            const SessionId s = next_session_++;
            auto c = std::make_unique<Connection>();
            c->fd = fd;
            c->session = s;
            add(fd, EPOLLIN, s);
            conns_.emplace(s, std::move(c));
            std::printf("session %u connected\n", s);
            std::fflush(stdout);
        }
    }

    void read_subscriptions() {
        char buf[64];
        sockaddr_in from{};
        socklen_t len = sizeof from;
        while (recvfrom(md_fd_, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &len) >= 0) {
            bool known = false;
            for (const auto& s : subscribers_) {
                known |= s.sin_addr.s_addr == from.sin_addr.s_addr && s.sin_port == from.sin_port;
            }
            if (!known) {
                subscribers_.push_back(from);
                char ip[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
                std::printf("market data subscriber %s:%u\n", ip, ntohs(from.sin_port));
                std::fflush(stdout);
            }
            len = sizeof from;
        }
    }

    void on_client_event(SessionId s, std::uint32_t events) {
        auto it = conns_.find(s);
        if (it == conns_.end()) return;
        Connection& c = *it->second;

        if (events & (EPOLLERR | EPOLLHUP)) {
            close_session(s, "hung up");
            return;
        }
        if (events & EPOLLIN) {
            while (true) {
                if (c.in.write_space() == 0) {
                    close_session(s, "input buffer overflow");
                    return;
                }
                const ssize_t n = recv(c.fd, c.in.write_ptr(), c.in.write_space(), 0);
                if (n == 0) {
                    close_session(s, "disconnected");
                    return;
                }
                if (n < 0) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    if (errno == EINTR) continue;
                    close_session(s, "read error");
                    return;
                }
                c.in.commit(static_cast<std::size_t>(n));
                proto::MsgType type;
                const char* msg;
                proto::Peek p;
                while ((p = c.in.next(type, msg)) == proto::Peek::Ready) {
                    const std::uint64_t t0 = now_ns();
                    const bool ok = engine_.on_message(s, type, msg);
                    // Private replies first (the sender hears about its own order before
                    // the rest of the market does), then the public market data.
                    if (reply_first_) flush_dirty();
                    flush_md();
                    engine_lat_.add(now_ns() - t0);  // includes sending replies and market data
                    if (!ok) {
                        close_session(s, "sent a message type clients may not send");
                        return;
                    }
                }
                if (p == proto::Peek::Bad) {
                    close_session(s, "malformed message");
                    return;
                }
            }
        }
        if (events & EPOLLOUT) flush(c);
    }

    void flush(Connection& c) {
        c.dirty = false;
        if (c.out.empty()) return;
        const long n = net::send_some(c.fd, c.out.data(), c.out.size());
        if (n < 0) {
            close_session(c.session, "write error");
            return;
        }
        c.out.erase(0, static_cast<std::size_t>(n));
        const bool want = !c.out.empty();
        if (c.out.size() > kMaxQueuedOutput) {
            close_session(c.session, "too slow reading replies");
            return;
        }
        if (want != c.want_write) {
            c.want_write = want;
            modify(c);
        }
    }

    // Replies are queued while a batch of input is processed, then written together:
    // one send() per connection per loop instead of one per message.
    void flush_dirty() {
        for (std::size_t i = 0; i < dirty_.size(); ++i) {
            auto it = conns_.find(dirty_[i]);
            if (it != conns_.end() && it->second->dirty) flush(*it->second);
        }
        dirty_.clear();
    }

    void close_session(SessionId s, const char* why) {
        auto it = conns_.find(s);
        if (it == conns_.end()) return;
        epoll_ctl(epfd_, EPOLL_CTL_DEL, it->second->fd, nullptr);
        close(it->second->fd);
        conns_.erase(it);
        engine_.on_disconnect(s);  // cancel its resting orders; others see it in market data
        flush_md();
        std::printf("session %u closed (%s)\n", s, why);
        std::fflush(stdout);
    }

    void print_stats() {
        const EngineStats& st = engine_.stats();
        std::printf("\nexchange stats\n");
        std::printf("  new orders      %llu\n", static_cast<unsigned long long>(st.new_orders));
        std::printf("  cancels         %llu\n", static_cast<unsigned long long>(st.cancels));
        std::printf("  rejects         %llu\n", static_cast<unsigned long long>(st.rejects));
        std::printf("  trades          %llu\n", static_cast<unsigned long long>(st.trades));
        std::printf("  market data     %llu messages in %llu datagrams\n", static_cast<unsigned long long>(md_sent_),
                    static_cast<unsigned long long>(md_datagrams_));
        std::printf("  resting orders  %zu\n", engine_.book().order_count());
        engine_lat_.print("engine per message");
    }

    Engine engine_;
    bool spin_;
    int listen_fd_ = -1, md_fd_ = -1, epfd_ = -1;
    SessionId next_session_ = 1;
    std::unordered_map<SessionId, std::unique_ptr<Connection>> conns_;
    std::vector<SessionId> dirty_;
    std::vector<sockaddr_in> subscribers_;
    bool batch_;
    bool reply_first_;
    char md_buf_[kMaxDatagram + proto::kMaxMessage];
    std::size_t md_len_ = 0;
    std::uint64_t md_sent_ = 0;
    std::uint64_t md_datagrams_ = 0;
    LatencyRecorder engine_lat_;
};

}  // namespace

int main(int argc, char** argv) {
    const Args args(argc, argv);
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);
    Server server(static_cast<std::uint16_t>(args.num("port", 9000)),
                  static_cast<std::uint16_t>(args.num("md-port", 9001)), args.flag("spin"),
                  !args.flag("no-batch"), !args.flag("md-first"));
    server.run();
    return 0;
}
