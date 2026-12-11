#pragma once
// Baseline L3 (order-by-order) book for every symbol: the CORRECTNESS REFERENCE.
//
// Deliberately simple and built from standard containers (std::map,
// std::unordered_map), so it heap-allocates and is NOT hot-path code. Its job is
// to be obviously correct; the fast book written later is tested against it.
//
// It is a parser handler: feed it with itch::parse_buffer(data, len, book, stats).
//
// L3 = we track every individual order. Each price level is the aggregate of the
// orders resting at that price (total shares, number of orders).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "itch/book_types.h"
#include "itch/messages.h"
#include "itch/parser.h"

namespace itch {

// Price levels for one symbol. std::map keeps keys sorted, so begin() is the
// best price: highest for bids (std::greater), lowest for asks (default std::less).
struct SymbolBook {
    std::map<Price, Level, std::greater<Price>> bids;
    std::map<Price, Level> asks;
};

class ReferenceBook : public NullHandler {
public:
    ReferenceBook();

    // ---- Parser callbacks (hide NullHandler's no-ops) ----
    void on_stock_directory(const StockDirectory& m);
    void on_add_order(const AddOrder& m);
    void on_add_order_mpid(const AddOrderMpid& m);
    void on_order_executed(const OrderExecuted& m);
    void on_order_executed_with_price(const OrderExecutedWithPrice& m);
    void on_order_cancel(const OrderCancel& m);
    void on_order_delete(const OrderDelete& m);
    void on_order_replace(const OrderReplace& m);
    // Trade ('P') is a match against a HIDDEN order, which was never in the
    // book, so it changes nothing: NullHandler's no-op is correct.

    // ---- Queries ----
    std::optional<LevelView> best_bid(std::uint16_t locate) const;
    std::optional<LevelView> best_ask(std::uint16_t locate) const;
    // Best `depth` levels, best first.
    std::vector<LevelView> bids(std::uint16_t locate, std::size_t depth) const;
    std::vector<LevelView> asks(std::uint16_t locate, std::size_t depth) const;

    // Stock locate for a symbol such as "AAPL" (learned from Stock Directory messages).
    std::optional<std::uint16_t> locate_of(std::string_view symbol) const;

    const Order* find_order(std::uint64_t order_ref) const;
    std::size_t live_orders() const { return orders_.size(); }
    const BookAnomalies& anomalies() const { return anomalies_; }

private:
    void add(std::uint16_t locate, std::uint64_t ref, char side, std::uint32_t shares, Price price);
    void reduce(std::uint64_t ref, std::uint32_t shares);  // E, C, X
    void remove(std::uint64_t ref);                        // D

    // Stock locate is a 16-bit number assigned per day, so a vector of 65536
    // books indexed by locate gives O(1) symbol lookup without hashing.
    std::vector<SymbolBook> books_;
    std::unordered_map<std::uint64_t, Order> orders_;  // order ref -> order
    std::unordered_map<std::string, std::uint16_t> locate_by_symbol_;
    BookAnomalies anomalies_;
};

}  // namespace itch
