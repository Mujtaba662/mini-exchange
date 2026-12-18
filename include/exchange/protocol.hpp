#pragma once
// Wire protocol (step 2).
//
// Every message is a fixed-size, packed struct that starts with the same 4-byte header:
//   length (total bytes, including the header) | type | version
// Fixed sizes mean the receiver knows how many bytes to wait for after reading the
// header, there's no parsing or allocation, and a message is one memcpy.
//
// Order entry (TCP, client <-> exchange): NewOrder, Cancel, Ack, Reject, Fill, CancelAck.
// Market data (UDP, exchange -> everyone): BookUpdate, TradePrint. Each carries a
// sequence number so a receiver can tell when a datagram was dropped.
//
// Byte order is little-endian (x86 and ARM servers). A static_assert enforces it.
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>

namespace exch::proto {

static_assert(std::endian::native == std::endian::little, "protocol assumes a little-endian host");

inline constexpr std::uint8_t kVersion = 1;

// BookUpdate::flags. One order can change several levels (a sweep). Its updates go out
// back to back and only the last one is marked, so a receiver checks its book after it.
inline constexpr std::uint8_t kEndOfEvent = 1;

enum class MsgType : std::uint8_t {
    NewOrder = 1,
    Cancel = 2,
    Ack = 3,
    Reject = 4,
    Fill = 5,
    CancelAck = 6,
    BookUpdate = 7,
    TradePrint = 8,
};

enum class RejectReason : std::uint8_t {
    InvalidOrder = 1,    // bad side, zero quantity, or price outside the band
    DuplicateId = 2,     // client reused a client_order_id that is still live
    UnknownOrder = 3,    // cancel for an order that isn't resting
    MalformedMessage = 4,
};

#pragma pack(push, 1)

struct Header {
    std::uint16_t length;
    MsgType type;
    std::uint8_t version;
};

// ---- client -> exchange ----

struct NewOrder {
    Header hdr;
    std::uint64_t client_order_id;
    std::int64_t price;  // ticks
    std::uint32_t qty;
    std::uint8_t side;   // 0 = buy, 1 = sell
};

struct Cancel {
    Header hdr;
    std::uint64_t client_order_id;
};

// ---- exchange -> client (only the owner of the order) ----

struct Ack {
    Header hdr;
    std::uint64_t client_order_id;
    std::uint64_t exchange_order_id;
};

struct Reject {
    Header hdr;
    std::uint64_t client_order_id;
    RejectReason reason;
};

struct Fill {
    Header hdr;
    std::uint64_t client_order_id;
    std::int64_t price;
    std::uint32_t qty;
    std::uint32_t leaves_qty;  // what is still open after this fill
    std::uint8_t side;
};

struct CancelAck {
    Header hdr;
    std::uint64_t client_order_id;
};

// ---- exchange -> everyone (UDP market data) ----

// New total quantity at one price level, plus the top of book after the change,
// so a receiver can check its own rebuilt book against the exchange's.
struct BookUpdate {
    Header hdr;
    std::uint64_t seq;
    std::uint64_t send_ns;  // exchange clock (CLOCK_MONOTONIC) just before sending
    std::int64_t price;
    std::uint64_t level_qty;  // 0 = level is gone
    std::int64_t best_bid;    // 0 = empty side
    std::int64_t best_ask;
    std::uint8_t side;
    std::uint8_t flags;  // kEndOfEvent on the last update caused by one incoming message
};

struct TradePrint {
    Header hdr;
    std::uint64_t seq;
    std::uint64_t send_ns;
    std::int64_t price;
    std::uint32_t qty;
    std::uint8_t aggressor_side;
};

#pragma pack(pop)

// ---- compile-time facts about each message ----

template <class M> struct Traits;
template <> struct Traits<NewOrder>   { static constexpr MsgType type = MsgType::NewOrder; };
template <> struct Traits<Cancel>     { static constexpr MsgType type = MsgType::Cancel; };
template <> struct Traits<Ack>        { static constexpr MsgType type = MsgType::Ack; };
template <> struct Traits<Reject>     { static constexpr MsgType type = MsgType::Reject; };
template <> struct Traits<Fill>       { static constexpr MsgType type = MsgType::Fill; };
template <> struct Traits<CancelAck>  { static constexpr MsgType type = MsgType::CancelAck; };
template <> struct Traits<BookUpdate> { static constexpr MsgType type = MsgType::BookUpdate; };
template <> struct Traits<TradePrint> { static constexpr MsgType type = MsgType::TradePrint; };

// Expected size for a type, or 0 if the type byte is not a known message.
constexpr std::size_t size_of(MsgType t) {
    switch (t) {
        case MsgType::NewOrder:   return sizeof(NewOrder);
        case MsgType::Cancel:     return sizeof(Cancel);
        case MsgType::Ack:        return sizeof(Ack);
        case MsgType::Reject:     return sizeof(Reject);
        case MsgType::Fill:       return sizeof(Fill);
        case MsgType::CancelAck:  return sizeof(CancelAck);
        case MsgType::BookUpdate: return sizeof(BookUpdate);
        case MsgType::TradePrint: return sizeof(TradePrint);
    }
    return 0;
}

inline constexpr std::size_t kMaxMessage = sizeof(BookUpdate);

// Builds a message with its header filled in; set the other fields after.
template <class M>
M make() {
    static_assert(std::is_trivially_copyable_v<M>);
    M m{};
    m.hdr.length = static_cast<std::uint16_t>(sizeof(M));
    m.hdr.type = Traits<M>::type;
    m.hdr.version = kVersion;
    return m;
}

// Copies a message into a byte buffer. Returns the number of bytes written.
template <class M>
std::size_t encode(const M& m, char* out) {
    std::memcpy(out, &m, sizeof(M));
    return sizeof(M);
}

// Copies bytes back into a message. The caller has already checked type and length.
template <class M>
M decode(const char* in) {
    M m;
    std::memcpy(&m, in, sizeof(M));
    return m;
}

enum class Peek { NeedMore, Ready, Bad };

// Looks at the start of a byte stream. Ready means a whole message of `type` is
// available and is `length` bytes long. Bad means the stream is corrupt (unknown type,
// wrong length, or wrong version) and the connection should be dropped.
inline Peek peek(const char* data, std::size_t avail, MsgType& type, std::size_t& length) {
    if (avail < sizeof(Header)) return Peek::NeedMore;
    Header h;
    std::memcpy(&h, data, sizeof(Header));
    const std::size_t expected = size_of(h.type);
    if (expected == 0 || h.length != expected || h.version != kVersion) return Peek::Bad;
    type = h.type;
    length = h.length;
    return avail >= length ? Peek::Ready : Peek::NeedMore;
}

// Byte buffer for a TCP stream: append whatever recv() returned, then pull out whole
// messages. TCP has no message boundaries, so one recv can hold half a message or
// several messages; this handles both.
class FrameReader {
public:
    // Space to recv() into. Call commit(n) afterwards.
    char* write_ptr() { compact(); return buf_ + end_; }
    std::size_t write_space() const { return sizeof(buf_) - end_; }
    void commit(std::size_t n) { end_ += n; }

    // Copies bytes in (used by tests and by anything that didn't recv() directly).
    bool append(const char* data, std::size_t n) {
        compact();
        if (n > write_space()) return false;
        std::memcpy(buf_ + end_, data, n);
        end_ += n;
        return true;
    }

    // Next whole message, if any. On Peek::Bad the reader stays stuck at the bad bytes.
    Peek next(MsgType& type, const char*& msg) {
        std::size_t len = 0;
        const Peek p = peek(buf_ + begin_, end_ - begin_, type, len);
        if (p == Peek::Ready) {
            msg = buf_ + begin_;
            begin_ += len;
        }
        return p;
    }

    std::size_t buffered() const { return end_ - begin_; }

private:
    void compact() {
        if (begin_ == 0) return;
        std::memmove(buf_, buf_ + begin_, end_ - begin_);
        end_ -= begin_;
        begin_ = 0;
    }

    char buf_[64 * 1024];
    std::size_t begin_ = 0;
    std::size_t end_ = 0;
};

inline std::uint8_t side_to_wire(bool buy) { return buy ? 0 : 1; }

}  // namespace exch::proto
