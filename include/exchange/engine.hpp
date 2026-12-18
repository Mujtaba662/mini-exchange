#pragma once
// The exchange's business logic, with no sockets in it (step 3).
//
// The network server turns bytes into messages and calls on_message(); the engine
// validates the order, runs it through the book, and emits:
//   * private replies (Ack, Reject, Fill, CancelAck) to the session that owns each order
//   * public market data (TradePrint, BookUpdate) for everyone
// Keeping this free of I/O means it can be tested with plain function calls.
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "exchange/fast_order_book.hpp"
#include "exchange/protocol.hpp"

namespace exch {

using SessionId = std::uint32_t;

// Where the engine's output goes. The server sends to sockets; tests record it.
class EngineSink {
public:
    virtual ~EngineSink() = default;
    virtual void to_session(SessionId session, const char* data, std::size_t len) = 0;
    virtual void market_data(const char* data, std::size_t len) = 0;
};

struct EngineStats {
    std::uint64_t new_orders = 0;
    std::uint64_t cancels = 0;
    std::uint64_t rejects = 0;
    std::uint64_t trades = 0;
    std::uint64_t md_messages = 0;
};

std::uint64_t now_ns();  // CLOCK_MONOTONIC, comparable across processes on one machine

class Engine {
public:
    explicit Engine(EngineSink& sink, Price max_price = 1 << 18);

    // Returns false if the message type isn't one a client may send (drop the client).
    bool on_message(SessionId session, proto::MsgType type, const char* msg);

    // Cancel-on-disconnect: a dropped connection's resting orders are pulled.
    void on_disconnect(SessionId session);

    const FastOrderBook& book() const { return book_; }
    const EngineStats& stats() const { return stats_; }
    std::uint64_t md_seq() const { return md_seq_; }

private:
    struct OrderInfo {
        SessionId session;
        std::uint64_t client_order_id;
        Side side;
        Price price;
        Qty leaves;
    };

    struct ClientKey {
        SessionId session;
        std::uint64_t client_order_id;
        bool operator==(const ClientKey&) const = default;
    };
    struct ClientKeyHash {
        std::size_t operator()(const ClientKey& k) const {
            return std::hash<std::uint64_t>{}(k.client_order_id * 0x9E3779B97F4A7C15ull ^ k.session);
        }
    };

    void handle_new(SessionId session, const proto::NewOrder& m);
    void handle_cancel(SessionId session, const proto::Cancel& m);
    void reject(SessionId session, std::uint64_t client_order_id, proto::RejectReason reason);
    void send_fill(const OrderInfo& o, Price price, Qty qty);
    void publish_trade(Price price, Qty qty, Side aggressor);
    void publish_level(Side side, Price price, bool end_of_event);
    void touch(Side side, Price price);
    void flush_levels();

    template <class M>
    void send(SessionId s, const M& m) {
        sink_.to_session(s, reinterpret_cast<const char*>(&m), sizeof(M));
    }

    EngineSink& sink_;
    FastOrderBook book_;
    std::vector<Trade> trades_;
    std::unordered_map<OrderId, OrderInfo> orders_;
    std::unordered_map<ClientKey, OrderId, ClientKeyHash> by_client_;
    std::vector<std::pair<Side, Price>> touched_;  // levels changed by the current message
    OrderId next_id_ = 1;
    std::uint64_t md_seq_ = 0;
    EngineStats stats_;
};

}  // namespace exch
