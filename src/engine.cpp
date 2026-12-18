#include "exchange/engine.hpp"

#include <algorithm>
#include <ctime>

namespace exch {

using namespace proto;

std::uint64_t now_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ull + static_cast<std::uint64_t>(ts.tv_nsec);
}

Engine::Engine(EngineSink& sink, Price max_price) : sink_(sink), book_(max_price, 1 << 20) {
    trades_.reserve(256);
    orders_.reserve(1 << 20);
    by_client_.reserve(1 << 20);
}

bool Engine::on_message(SessionId session, MsgType type, const char* msg) {
    switch (type) {
        case MsgType::NewOrder:
            handle_new(session, decode<NewOrder>(msg));
            return true;
        case MsgType::Cancel:
            handle_cancel(session, decode<Cancel>(msg));
            return true;
        default:
            return false;  // clients may only send NewOrder and Cancel
    }
}

void Engine::handle_new(SessionId session, const NewOrder& m) {
    ++stats_.new_orders;
    if (m.side > 1 || m.qty == 0 || m.price <= 0 || m.price >= book_.max_price()) {
        reject(session, m.client_order_id, RejectReason::InvalidOrder);
        return;
    }
    const ClientKey key{session, m.client_order_id};
    if (by_client_.count(key)) {
        reject(session, m.client_order_id, RejectReason::DuplicateId);
        return;
    }

    const Side side = m.side == 0 ? Side::Buy : Side::Sell;
    const OrderId id = next_id_++;
    trades_.clear();
    book_.add_limit(id, side, m.price, m.qty, trades_);

    auto ack = make<Ack>();
    ack.client_order_id = m.client_order_id;
    ack.exchange_order_id = id;
    send(session, ack);

    OrderInfo incoming{session, m.client_order_id, side, m.price, m.qty};
    for (const Trade& t : trades_) {
        ++stats_.trades;
        auto it = orders_.find(t.resting_id);
        OrderInfo& resting = it->second;
        resting.leaves -= t.qty;
        send_fill(resting, t.price, t.qty);
        touch(resting.side, t.price);
        if (resting.leaves == 0) {
            by_client_.erase(ClientKey{resting.session, resting.client_order_id});
            orders_.erase(it);
        }
        incoming.leaves -= t.qty;
        send_fill(incoming, t.price, t.qty);
        publish_trade(t.price, t.qty, side);
    }

    if (incoming.leaves > 0) {  // the rest of the order now rests in the book
        orders_.emplace(id, incoming);
        by_client_.emplace(key, id);
        touch(side, m.price);
    }
    flush_levels();
}

void Engine::handle_cancel(SessionId session, const Cancel& m) {
    ++stats_.cancels;
    auto key_it = by_client_.find(ClientKey{session, m.client_order_id});
    if (key_it == by_client_.end()) {
        reject(session, m.client_order_id, RejectReason::UnknownOrder);
        return;
    }
    const OrderId id = key_it->second;
    const OrderInfo info = orders_.at(id);
    book_.cancel(id);
    orders_.erase(id);
    by_client_.erase(key_it);

    auto ack = make<CancelAck>();
    ack.client_order_id = m.client_order_id;
    send(session, ack);
    touch(info.side, info.price);
    flush_levels();
}

void Engine::on_disconnect(SessionId session) {
    std::vector<OrderId> mine;
    for (const auto& [id, info] : orders_) {
        if (info.session == session) mine.push_back(id);
    }
    std::sort(mine.begin(), mine.end());  // deterministic order of market data
    for (const OrderId id : mine) {
        const OrderInfo info = orders_.at(id);
        book_.cancel(id);
        by_client_.erase(ClientKey{info.session, info.client_order_id});
        orders_.erase(id);
        touch(info.side, info.price);
    }
    flush_levels();
}

void Engine::reject(SessionId session, std::uint64_t client_order_id, RejectReason reason) {
    ++stats_.rejects;
    auto r = make<Reject>();
    r.client_order_id = client_order_id;
    r.reason = reason;
    send(session, r);
}

void Engine::send_fill(const OrderInfo& o, Price price, Qty qty) {
    auto f = make<Fill>();
    f.client_order_id = o.client_order_id;
    f.price = price;
    f.qty = static_cast<std::uint32_t>(qty);
    f.leaves_qty = static_cast<std::uint32_t>(o.leaves);
    f.side = side_to_wire(o.side == Side::Buy);
    send(o.session, f);
}

void Engine::publish_trade(Price price, Qty qty, Side aggressor) {
    auto t = make<TradePrint>();
    t.seq = ++md_seq_;
    t.price = price;
    t.qty = static_cast<std::uint32_t>(qty);
    t.aggressor_side = side_to_wire(aggressor == Side::Buy);
    t.send_ns = now_ns();
    ++stats_.md_messages;
    sink_.market_data(reinterpret_cast<const char*>(&t), sizeof t);
}

void Engine::touch(Side side, Price price) {
    for (const auto& [s, p] : touched_) {
        if (s == side && p == price) return;
    }
    touched_.emplace_back(side, price);
}

// One BookUpdate per level that changed, sent after the book is final, so the
// top of book carried in each update is the true state after this message.
void Engine::flush_levels() {
    for (std::size_t i = 0; i < touched_.size(); ++i) {
        publish_level(touched_[i].first, touched_[i].second, i + 1 == touched_.size());
    }
    touched_.clear();
}

void Engine::publish_level(Side side, Price price, bool end_of_event) {
    auto u = make<BookUpdate>();
    u.seq = ++md_seq_;
    u.price = price;
    u.level_qty = book_.depth_at(side, price);
    u.best_bid = book_.best_bid().value_or(0);
    u.best_ask = book_.best_ask().value_or(0);
    u.side = side_to_wire(side == Side::Buy);
    u.flags = end_of_event ? kEndOfEvent : 0;
    u.send_ns = now_ns();
    ++stats_.md_messages;
    sink_.market_data(reinterpret_cast<const char*>(&u), sizeof u);
}

}  // namespace exch
