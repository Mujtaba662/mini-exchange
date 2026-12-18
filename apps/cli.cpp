// A tiny interactive exchange. Type orders and watch them match.
//
//   buy <price> <qty>      sell <price> <qty>
//   cancel <id>            book            quit
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "exchange/order_book.hpp"

using namespace exch;

static void print_book(const OrderBook& book) {
    const auto asks = book.levels(Side::Sell, 5);
    const auto bids = book.levels(Side::Buy, 5);
    std::cout << "      price    qty\n";
    for (auto it = asks.rbegin(); it != asks.rend(); ++it)
        std::cout << "  ask " << it->first << "    " << it->second << "\n";
    std::cout << "  ----------------\n";
    for (const auto& [price, qty] : bids) std::cout << "  bid " << price << "    " << qty << "\n";
    if (asks.empty() && bids.empty()) std::cout << "  (empty)\n";
}

int main() {
    OrderBook book;
    std::vector<Trade> trades;
    OrderId next_id = 1;
    std::string line;

    std::cout << "commands: buy <price> <qty> | sell <price> <qty> | cancel <id> | book | quit\n> ";
    while (std::getline(std::cin, line)) {
        std::istringstream in(line);
        std::string cmd;
        in >> cmd;

        if (cmd == "quit" || cmd == "exit") break;
        if (cmd == "book") {
            print_book(book);
        } else if (cmd == "buy" || cmd == "sell") {
            Price price = 0;
            Qty qty = 0;
            if (!(in >> price >> qty)) {
                std::cout << "usage: " << cmd << " <price> <qty>\n";
            } else {
                trades.clear();
                const OrderId id = next_id;
                if (!book.add_limit(id, cmd == "buy" ? Side::Buy : Side::Sell, price, qty, trades)) {
                    std::cout << "rejected (price and qty must be positive)\n";
                } else {
                    ++next_id;
                    std::cout << "order " << id << " accepted\n";
                    for (const auto& t : trades)
                        std::cout << "  TRADE " << t.qty << " @ " << t.price << "  (resting order "
                                  << t.resting_id << ")\n";
                    if (book.contains(id)) std::cout << "  remainder is resting in the book\n";
                }
            }
        } else if (cmd == "cancel") {
            OrderId id = 0;
            if (!(in >> id)) {
                std::cout << "usage: cancel <id>\n";
            } else {
                std::cout << (book.cancel(id) ? "cancelled\n" : "no such resting order\n");
            }
        } else if (!cmd.empty()) {
            std::cout << "unknown command\n";
        }
        std::cout << "> ";
    }
    return 0;
}
