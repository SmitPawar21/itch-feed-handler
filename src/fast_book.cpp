#include "itch/fast_book.h"

#include <algorithm>
#include <cassert>
#include <cstring>

namespace itch {
namespace {

Side to_side(char c) { return c == 'B' ? Side::Buy : Side::Sell; }

// Smallest price step allowed by Reg NMS: $0.01 at or above $1.00, $0.0001 below.
// Prices that don't match the tick still work: they just go to the overflow map.
Price tick_for(Price price) { return price >= kPriceScale ? 100 : 1; }

}  // namespace

FastBook::FastBook(const FastBookConfig& config)
    : config_(config),
      levels_(static_cast<std::int32_t>(config.levels_per_side)),
      orders_(config.max_orders),
      // Huge-page backed and NOT prefaulted: the OS commits memory only when a
      // symbol is first used (activate() zeroes that symbol's window), so unused
      // locates cost nothing. One 2 MB page holds the windows of several symbols.
      window_storage_(static_cast<std::size_t>(config.max_symbols) * 2 *
                      config.levels_per_side),
      overflow_buffer_(new std::byte[config.overflow_bytes]),
      // The arena hands out consecutive chunks of overflow_buffer_. Its upstream
      // is null_memory_resource, so running out throws bad_alloc instead of
      // silently falling back to malloc (inside a noexcept callback that means
      // std::terminate: size overflow_bytes with headroom).
      overflow_arena_(overflow_buffer_.get(), config.overflow_bytes,
                      std::pmr::null_memory_resource()),
      // The pool sits on the arena and recycles freed map nodes.
      overflow_pool_(&overflow_arena_),
      symbol_names_(config.max_symbols, Symbol{}) {
    symbols_.reserve(config.max_symbols);
    for (std::uint32_t i = 0; i < config.max_symbols; ++i) symbols_.emplace_back(&overflow_pool_);
}

// ---- Parser callbacks ------------------------------------------------------

void FastBook::on_stock_directory(const StockDirectory& m) noexcept {
    if (m.header.stock_locate < config_.max_symbols) symbol_names_[m.header.stock_locate] = m.stock;
}

void FastBook::on_add_order(const AddOrder& m) noexcept {
    add(m.header.stock_locate, m.order_ref, m.side, m.shares, m.price);
}

void FastBook::on_add_order_mpid(const AddOrderMpid& m) noexcept {
    add(m.header.stock_locate, m.order_ref, m.side, m.shares, m.price);
}

void FastBook::on_order_executed(const OrderExecuted& m) noexcept {
    reduce(m.order_ref, m.executed_shares);
}

void FastBook::on_order_executed_with_price(const OrderExecutedWithPrice& m) noexcept {
    reduce(m.order_ref, m.executed_shares);  // order rests at its own price, as in 'E'
}

void FastBook::on_order_cancel(const OrderCancel& m) noexcept {
    reduce(m.order_ref, m.cancelled_shares);
}

void FastBook::on_order_delete(const OrderDelete& m) noexcept { remove(m.order_ref); }

void FastBook::on_order_replace(const OrderReplace& m) noexcept {
    const Order* old = orders_.find(m.original_order_ref);
    if (old == nullptr) {
        ++anomalies_.unknown_ref;
        return;
    }
    const Order copy = *old;  // remove() frees the slot `old` points to
    remove(m.original_order_ref);
    add(copy.locate, m.new_order_ref, static_cast<char>(copy.side), m.shares, m.price);
}

// ---- Order operations ----------------------------------------------------

void FastBook::add(std::uint16_t locate, std::uint64_t ref, char side, std::uint32_t shares,
                   Price price) noexcept {
    if (locate >= config_.max_symbols) {
        ++anomalies_.capacity_exceeded;
        return;
    }
    const Side s = to_side(side);
    switch (orders_.insert(ref, Order{locate, s, price, shares})) {
        case OrderTable::InsertResult::Inserted:
            break;
        case OrderTable::InsertResult::Duplicate:
            ++anomalies_.duplicate_ref;
            return;
        case OrderTable::InsertResult::Full:
            ++anomalies_.capacity_exceeded;
            return;
    }
    stats_.peak_orders = std::max(stats_.peak_orders, orders_.size());

    SymbolState& sym = symbols_[locate];
    if (!sym.active) activate(sym, locate, price);
    level_add(sym, s, price, shares);
}

void FastBook::reduce(std::uint64_t ref, std::uint32_t shares) noexcept {
    Order* order = orders_.find(ref);
    if (order == nullptr) {
        ++anomalies_.unknown_ref;
        return;
    }
    // Same policy as ReferenceBook: assert in Debug, clamp + count in Release.
    assert(shares <= order->quantity && "execute/cancel more than remaining");
    if (shares > order->quantity) {
        ++anomalies_.over_fill;
        shares = order->quantity;
    }
    order->quantity -= shares;
    const bool order_gone = order->quantity == 0;
    level_remove(symbols_[order->locate], order->side, order->price, shares, order_gone);
    if (order_gone) orders_.erase(ref);
}

void FastBook::remove(std::uint64_t ref) noexcept {
    const Order* order = orders_.find(ref);
    if (order == nullptr) {
        ++anomalies_.unknown_ref;
        return;
    }
    level_remove(symbols_[order->locate], order->side, order->price, order->quantity, true);
    orders_.erase(ref);
}

// ---- Window management ---------------------------------------------------

void FastBook::activate(SymbolState& s, std::uint16_t locate, Price center) noexcept {
    Level* window = window_storage_.data() + static_cast<std::size_t>(locate) * 2 * levels_;
    s.bids = window;
    s.asks = window + levels_;
    std::fill(s.bids, s.bids + 2 * levels_, Level{});  // first touch of these pages
    s.active = true;
    s.best_bid = -1;
    s.best_ask = -1;
    set_window(s, center);
}

// Place the window so that `center` sits in its middle, aligned to the tick.
void FastBook::set_window(SymbolState& s, Price center) const noexcept {
    s.tick = tick_for(center);
    const std::uint64_t half = static_cast<std::uint64_t>(levels_ / 2) * s.tick;
    const std::uint64_t aligned = center / s.tick * s.tick;
    s.base = static_cast<Price>(aligned > half ? aligned - half : 0);
}

// Window slot for `price`, or -1 if it belongs in the overflow map.
std::int32_t FastBook::window_index(const SymbolState& s, Price price) const noexcept {
    if (price < s.base) return -1;
    const Price offset = price - s.base;
    if (offset % s.tick != 0) return -1;  // not on the tick grid
    const Price index = offset / s.tick;
    return index < static_cast<Price>(levels_) ? static_cast<std::int32_t>(index) : -1;
}

Price FastBook::price_at(const SymbolState& s, std::int32_t index) const noexcept {
    return s.base + static_cast<Price>(index) * s.tick;
}

// Best price on one side, looking at both the window and the overflow map.
std::optional<Price> FastBook::best_price(const SymbolState& s, Side side) const noexcept {
    std::optional<Price> best;
    if (side == Side::Buy) {
        if (s.best_bid >= 0) best = price_at(s, s.best_bid);
        if (!s.overflow_bids.empty()) {
            const Price p = s.overflow_bids.rbegin()->first;  // highest
            if (!best || p > *best) best = p;
        }
    } else {
        if (s.best_ask >= 0) best = price_at(s, s.best_ask);
        if (!s.overflow_asks.empty()) {
            const Price p = s.overflow_asks.begin()->first;  // lowest
            if (!best || p < *best) best = p;
        }
    }
    return best;
}

// Where to centre the window for a new best `price`: the midpoint between it and
// the other side's best, so both touches fit, unless they're too far apart for
// one window, in which case centre on the new price itself.
Price FastBook::recenter_point(const SymbolState& s, Side side, Price price) const noexcept {
    const auto other = best_price(s, side == Side::Buy ? Side::Sell : Side::Buy);
    if (!other) return price;
    const Price distance = price > *other ? price - *other : *other - price;
    const std::uint64_t half_range = static_cast<std::uint64_t>(levels_ / 2) * tick_for(price);
    if (distance >= half_range) return price;
    return static_cast<Price>((static_cast<std::uint64_t>(price) + *other) / 2);
}

// Move the window to `center`. O(window + overflow levels moved): rare by design.
void FastBook::recenter(SymbolState& s, Price center) noexcept {
    ++stats_.recenters;

    // 1. Every window level goes to the overflow maps (prices are preserved).
    for (std::int32_t i = 0; i < levels_; ++i) {
        if (s.bids[i].order_count != 0) s.overflow_bids[price_at(s, i)] = s.bids[i];
        if (s.asks[i].order_count != 0) s.overflow_asks[price_at(s, i)] = s.asks[i];
        s.bids[i] = Level{};
        s.asks[i] = Level{};
    }

    // 2. Move the window.
    set_window(s, center);

    // 3. Pull back every overflow level that now fits, restoring the invariant
    //    "in window iff window_index(price) >= 0".
    const std::uint64_t end = s.base + static_cast<std::uint64_t>(levels_) * s.tick;
    auto pull = [&](OverflowMap& map, Level* levels) {
        for (auto it = map.lower_bound(s.base); it != map.end() && it->first < end;) {
            const std::int32_t i = window_index(s, it->first);
            if (i >= 0) {
                levels[i] = it->second;
                it = map.erase(it);
            } else {
                ++it;
            }
        }
    };
    pull(s.overflow_bids, s.bids);
    pull(s.overflow_asks, s.asks);

    // 4. Find the best indices by scanning from the best end of each side.
    s.best_bid = -1;
    for (std::int32_t i = levels_ - 1; i >= 0; --i) {
        if (s.bids[i].order_count != 0) {
            s.best_bid = i;
            break;
        }
    }
    s.best_ask = -1;
    for (std::int32_t i = 0; i < levels_; ++i) {
        if (s.asks[i].order_count != 0) {
            s.best_ask = i;
            break;
        }
    }
}

// ---- Level updates (the hot path) ------------------------------------------

void FastBook::level_add(SymbolState& s, Side side, Price price, std::uint32_t shares) noexcept {
    std::int32_t i = window_index(s, price);
    if (i < 0) {
        // Outside the window. If it's the new best price the market has moved:
        // re-centre so the touch stays in the fast array.
        const auto best = best_price(s, side);
        const bool improves =
            !best || (side == Side::Buy ? price > *best : price < *best);
        if (improves) {
            recenter(s, recenter_point(s, side, price));
            i = window_index(s, price);
        }
    }

    if (i < 0) {  // still outside (far away, or off the tick grid): slow path
        ++stats_.overflow_adds;
        OverflowMap& map = side == Side::Buy ? s.overflow_bids : s.overflow_asks;
        Level& level = map[price];  // value-initialised (zeros) if new
        level.quantity += shares;
        ++level.order_count;
        return;
    }

    if (side == Side::Buy) {
        s.bids[i].quantity += shares;
        ++s.bids[i].order_count;
        if (i > s.best_bid) s.best_bid = i;  // higher bid is better
    } else {
        s.asks[i].quantity += shares;
        ++s.asks[i].order_count;
        if (s.best_ask < 0 || i < s.best_ask) s.best_ask = i;  // lower ask is better
    }
}

void FastBook::level_remove(SymbolState& s, Side side, Price price, std::uint32_t shares,
                            bool order_left) noexcept {
    const std::int32_t i = window_index(s, price);
    if (i < 0) {
        OverflowMap& map = side == Side::Buy ? s.overflow_bids : s.overflow_asks;
        const auto it = map.find(price);
        assert(it != map.end() && "every live order must have a level");
        it->second.quantity -= shares;
        if (order_left) --it->second.order_count;
        if (it->second.order_count == 0) map.erase(it);
        return;
    }

    Level& level = side == Side::Buy ? s.bids[i] : s.asks[i];
    assert(level.quantity >= shares);
    level.quantity -= shares;
    if (order_left) --level.order_count;
    if (level.order_count != 0) return;

    // The level emptied. If it was the best, walk outward to the next non-empty
    // level. Usually a few steps: levels near the touch are dense.
    if (side == Side::Buy && i == s.best_bid) {
        do {
            --s.best_bid;
        } while (s.best_bid >= 0 && s.bids[s.best_bid].order_count == 0);
    } else if (side == Side::Sell && i == s.best_ask) {
        do {
            ++s.best_ask;
        } while (s.best_ask < levels_ && s.asks[s.best_ask].order_count == 0);
        if (s.best_ask == levels_) s.best_ask = -1;
    }
}

// ---- Queries ---------------------------------------------------------------

const FastBook::SymbolState* FastBook::symbol(std::uint16_t locate) const {
    if (locate >= config_.max_symbols || !symbols_[locate].active) return nullptr;
    return &symbols_[locate];
}

std::optional<LevelView> FastBook::best_bid(std::uint16_t locate) const {
    const auto levels = bids(locate, 1);
    if (levels.empty()) return std::nullopt;
    return levels.front();
}

std::optional<LevelView> FastBook::best_ask(std::uint16_t locate) const {
    const auto levels = asks(locate, 1);
    if (levels.empty()) return std::nullopt;
    return levels.front();
}

// Depth = merge of two sorted sequences: window levels walking down from the
// best index, and overflow levels from highest price down. A price is never in
// both (see the invariant), so there are no ties.
std::vector<LevelView> FastBook::bids(std::uint16_t locate, std::size_t depth) const {
    std::vector<LevelView> out;
    const SymbolState* s = symbol(locate);
    if (s == nullptr) return out;

    std::int32_t i = s->best_bid;
    auto it = s->overflow_bids.rbegin();
    while (out.size() < depth) {
        const bool have_window = i >= 0;
        const bool have_overflow = it != s->overflow_bids.rend();
        if (!have_window && !have_overflow) break;
        if (have_window && (!have_overflow || price_at(*s, i) > it->first)) {
            out.push_back(LevelView{price_at(*s, i), s->bids[i].quantity, s->bids[i].order_count});
            do {
                --i;
            } while (i >= 0 && s->bids[i].order_count == 0);
        } else {
            out.push_back(LevelView{it->first, it->second.quantity, it->second.order_count});
            ++it;
        }
    }
    return out;
}

std::vector<LevelView> FastBook::asks(std::uint16_t locate, std::size_t depth) const {
    std::vector<LevelView> out;
    const SymbolState* s = symbol(locate);
    if (s == nullptr) return out;

    std::int32_t i = s->best_ask;
    auto it = s->overflow_asks.begin();
    while (out.size() < depth) {
        const bool have_window = i >= 0 && i < levels_;
        const bool have_overflow = it != s->overflow_asks.end();
        if (!have_window && !have_overflow) break;
        if (have_window && (!have_overflow || price_at(*s, i) < it->first)) {
            out.push_back(LevelView{price_at(*s, i), s->asks[i].quantity, s->asks[i].order_count});
            do {
                ++i;
            } while (i < levels_ && s->asks[i].order_count == 0);
        } else {
            out.push_back(LevelView{it->first, it->second.quantity, it->second.order_count});
            ++it;
        }
    }
    return out;
}

std::optional<std::uint16_t> FastBook::locate_of(std::string_view symbol_name) const {
    // Linear scan over ~10k names: a query, not hot path, and needs no extra index.
    for (std::uint32_t locate = 0; locate < config_.max_symbols; ++locate) {
        const Symbol& name = symbol_names_[locate];
        std::size_t len = name.size();
        while (len > 0 && (name[len - 1] == ' ' || name[len - 1] == '\0')) --len;
        if (len > 0 && std::string_view(name.data(), len) == symbol_name) {
            return static_cast<std::uint16_t>(locate);
        }
    }
    return std::nullopt;
}

}  // namespace itch
