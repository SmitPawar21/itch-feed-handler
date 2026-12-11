#pragma once
// Optimised L3 order book. Same public interface as ReferenceBook, and proven
// equal to it by the differential tests (tests/test_fast_book.cpp, itch_diff).
//
// Per symbol, per side:
//   * a flat WINDOW of `levels_per_side` price levels, one per tick, starting at
//     `base`: index = (price - base) / tick. Updating a level is one array access,
//     versus std::map's O(log n) tree walk and a malloc per new price.
//   * best_bid / best_ask: index of the best non-empty level in the window, kept
//     up to date on every add/remove, so the top of book is O(1).
//   * an OVERFLOW map for prices that don't fit the window (far from the market,
//     or not a multiple of the tick).
//
// Out-of-window prices: overflow map AND re-centring (the trade-off):
//   * Overflow map only: always correct, but if the market drifts out of the
//     window, the top of book ends up in the map and every update at the touch
//     pays the slow path. The fast path silently stops being fast.
//   * Re-centring only: keeps the touch in the array, but one far-away order (a
//     $0.01 stub bid) cannot fit anywhere, and each re-centre costs O(window).
//   * Both (what we do): an order outside the window that would become the NEW
//     BEST price re-centres the window on the market (rare, O(window)); other
//     outliers go to the overflow map, which is rarely touched and never on the
//     hot path. Invariant: a price's level lives in the window iff
//     window_index(price) >= 0, so every lookup knows where to go.
//
// Memory: everything is allocated in the constructor from FastBookConfig. The
// overflow maps use std::pmr: their nodes come from a pool carved out of one
// buffer allocated up front, so replay never calls malloc. (Caveat: pmr allocates
// through a virtual call. That's acceptable only because overflow is the cold path.)

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <string_view>
#include <vector>

#include "itch/book_types.h"
#include "itch/huge_buffer.h"
#include "itch/messages.h"
#include "itch/order_table.h"
#include "itch/parser.h"

namespace itch {

struct FastBookConfig {
    std::size_t max_orders = std::size_t{1} << 23;          // live orders (8M)
    std::uint32_t max_symbols = 16384;                      // stock locates 0..max-1
    std::uint32_t levels_per_side = 1024;                   // window size (ticks)
    std::size_t overflow_bytes = std::size_t{256} << 20;    // pool for overflow levels
};

// Counters that show how often the slow paths ran.
struct FastBookStats {
    std::uint64_t recenters = 0;      // window moved
    std::uint64_t overflow_adds = 0;  // adds that landed in an overflow map
    std::size_t peak_orders = 0;      // most live orders at any time
};

class FastBook : public NullHandler {
public:
    explicit FastBook(const FastBookConfig& config = FastBookConfig{});

    // Owns big pre-allocated buffers and raw pointers into them: no copies.
    FastBook(const FastBook&) = delete;
    FastBook& operator=(const FastBook&) = delete;

    // ---- Parser callbacks (no allocation, no exceptions) ----
    void on_stock_directory(const StockDirectory& m) noexcept;
    void on_add_order(const AddOrder& m) noexcept;
    void on_add_order_mpid(const AddOrderMpid& m) noexcept;
    void on_order_executed(const OrderExecuted& m) noexcept;
    void on_order_executed_with_price(const OrderExecutedWithPrice& m) noexcept;
    void on_order_cancel(const OrderCancel& m) noexcept;
    void on_order_delete(const OrderDelete& m) noexcept;
    void on_order_replace(const OrderReplace& m) noexcept;

    // ---- Queries (same as ReferenceBook; not hot path, may allocate) ----
    std::optional<LevelView> best_bid(std::uint16_t locate) const;
    std::optional<LevelView> best_ask(std::uint16_t locate) const;
    std::vector<LevelView> bids(std::uint16_t locate, std::size_t depth) const;
    std::vector<LevelView> asks(std::uint16_t locate, std::size_t depth) const;
    std::optional<std::uint16_t> locate_of(std::string_view symbol) const;
    const Order* find_order(std::uint64_t order_ref) const { return orders_.find(order_ref); }
    std::size_t live_orders() const { return orders_.size(); }
    const BookAnomalies& anomalies() const { return anomalies_; }

    const FastBookStats& stats() const { return stats_; }
    std::uint64_t order_table_rebuilds() const { return orders_.rebuilds(); }

private:
    using OverflowMap = std::pmr::map<Price, Level>;  // ascending price for both sides

    struct SymbolState {
        explicit SymbolState(std::pmr::memory_resource* pool)
            : overflow_bids(pool), overflow_asks(pool) {}

        bool active = false;   // window assigned (first order seen)
        Price base = 0;        // price of window index 0
        Price tick = 1;        // price step between window slots
        std::int32_t best_bid = -1;  // window index of best bid, -1 = none in window
        std::int32_t best_ask = -1;  // window index of best ask, -1 = none in window
        Level* bids = nullptr;       // levels_per_side levels, in window_storage_
        Level* asks = nullptr;
        OverflowMap overflow_bids;
        OverflowMap overflow_asks;
    };

    void add(std::uint16_t locate, std::uint64_t ref, char side, std::uint32_t shares,
             Price price) noexcept;
    void reduce(std::uint64_t ref, std::uint32_t shares) noexcept;
    void remove(std::uint64_t ref) noexcept;

    void activate(SymbolState& s, std::uint16_t locate, Price center) noexcept;
    void set_window(SymbolState& s, Price center) const noexcept;
    void recenter(SymbolState& s, Price center) noexcept;
    Price recenter_point(const SymbolState& s, Side side, Price price) const noexcept;
    std::int32_t window_index(const SymbolState& s, Price price) const noexcept;
    Price price_at(const SymbolState& s, std::int32_t index) const noexcept;
    std::optional<Price> best_price(const SymbolState& s, Side side) const noexcept;
    void level_add(SymbolState& s, Side side, Price price, std::uint32_t shares) noexcept;
    void level_remove(SymbolState& s, Side side, Price price, std::uint32_t shares,
                      bool order_left) noexcept;
    const SymbolState* symbol(std::uint16_t locate) const;

    // Declaration order matters: members are constructed top to bottom and
    // destroyed bottom to top, so the pool outlives the maps that use it.
    FastBookConfig config_;
    std::int32_t levels_;  // = config_.levels_per_side, as a signed index type
    OrderTable orders_;
    HugeBuffer<Level> window_storage_;               // max_symbols * 2 * levels_
    std::unique_ptr<std::byte[]> overflow_buffer_;   // backing memory for the pool
    std::pmr::monotonic_buffer_resource overflow_arena_;
    std::pmr::unsynchronized_pool_resource overflow_pool_;
    std::vector<SymbolState> symbols_;  // indexed by stock locate
    std::vector<Symbol> symbol_names_;  // indexed by stock locate
    BookAnomalies anomalies_;
    FastBookStats stats_;
};

}  // namespace itch
