#include "itch/reference_book.h"

#include <cassert>

namespace itch {
namespace {

// The bid and ask maps have different types (different comparators), so the
// level helpers are templates: one body works for both sides.

template <class Levels>
void add_to_level(Levels& levels, Price price, std::uint32_t shares) {
    Level& level = levels[price];  // creates an empty level if the price is new
    level.quantity += shares;
    ++level.order_count;
}

// Takes `shares` off the level at `price`. If `order_left` is true, one order
// also left the level. A level with no orders is erased, so begin() is always
// a real, non-empty best price.
template <class Levels>
void remove_from_level(Levels& levels, Price price, std::uint32_t shares, bool order_left) {
    const auto it = levels.find(price);
    assert(it != levels.end() && "every live order must have a level");
    assert(it->second.quantity >= shares);
    it->second.quantity -= shares;
    if (order_left) --it->second.order_count;
    if (it->second.order_count == 0) {
        assert(it->second.quantity == 0);
        levels.erase(it);
    }
}

template <class Levels>
std::vector<LevelView> top_levels(const Levels& levels, std::size_t depth) {
    std::vector<LevelView> out;
    for (auto it = levels.begin(); it != levels.end() && out.size() < depth; ++it) {
        out.push_back(LevelView{it->first, it->second.quantity, it->second.order_count});
    }
    return out;
}

// "AAPL    " -> "AAPL": symbols are right-padded with spaces.
std::string trim_symbol(const Symbol& s) {
    std::size_t len = s.size();
    while (len > 0 && s[len - 1] == ' ') --len;
    return std::string(s.data(), len);
}

}  // namespace

ReferenceBook::ReferenceBook() : books_(65536) {}

// ---- Parser callbacks ----------------------------------------------------

void ReferenceBook::on_stock_directory(const StockDirectory& m) {
    locate_by_symbol_[trim_symbol(m.stock)] = m.header.stock_locate;
}

void ReferenceBook::on_add_order(const AddOrder& m) {
    add(m.header.stock_locate, m.order_ref, m.side, m.shares, m.price);
}

void ReferenceBook::on_add_order_mpid(const AddOrderMpid& m) {
    add(m.header.stock_locate, m.order_ref, m.side, m.shares, m.price);
}

void ReferenceBook::on_order_executed(const OrderExecuted& m) {
    reduce(m.order_ref, m.executed_shares);
}

// The execution price can differ from the order's price (e.g. in a cross), but
// the order rests at ITS OWN price, so the book update is the same as 'E'.
void ReferenceBook::on_order_executed_with_price(const OrderExecutedWithPrice& m) {
    reduce(m.order_ref, m.executed_shares);
}

void ReferenceBook::on_order_cancel(const OrderCancel& m) {
    reduce(m.order_ref, m.cancelled_shares);
}

void ReferenceBook::on_order_delete(const OrderDelete& m) { remove(m.order_ref); }

// Replace = delete the old order + add a new one with a new reference, new
// shares and new price. Side and symbol are NOT in the message: they are
// inherited from the original order. The new order also loses time priority.
void ReferenceBook::on_order_replace(const OrderReplace& m) {
    const auto it = orders_.find(m.original_order_ref);
    if (it == orders_.end()) {
        ++anomalies_.unknown_ref;  // can't add the new order without knowing its side
        return;
    }
    const Order old = it->second;  // copy: remove() erases the table entry
    remove(m.original_order_ref);
    add(old.locate, m.new_order_ref, static_cast<char>(old.side), m.shares, m.price);
}

// ---- Core operations -----------------------------------------------------

void ReferenceBook::add(std::uint16_t locate, std::uint64_t ref, char side, std::uint32_t shares,
                        Price price) {
    const Side s = (side == 'B') ? Side::Buy : Side::Sell;
    if (!orders_.emplace(ref, Order{locate, s, price, shares}).second) {
        ++anomalies_.duplicate_ref;
        return;
    }
    SymbolBook& book = books_[locate];
    if (s == Side::Buy) {
        add_to_level(book.bids, price, shares);
    } else {
        add_to_level(book.asks, price, shares);
    }
}

void ReferenceBook::reduce(std::uint64_t ref, std::uint32_t shares) {
    const auto it = orders_.find(ref);
    if (it == orders_.end()) {
        ++anomalies_.unknown_ref;
        return;
    }
    Order& order = it->second;

    // A correct feed never executes/cancels more than the order has left.
    // Debug builds stop here so the bug is impossible to miss; release builds
    // clamp so the book stays internally consistent, and count it.
    assert(shares <= order.quantity && "execute/cancel more than remaining");
    if (shares > order.quantity) {
        ++anomalies_.over_fill;
        shares = order.quantity;
    }

    order.quantity -= shares;
    const bool order_gone = order.quantity == 0;  // fully executed / cancelled
    SymbolBook& book = books_[order.locate];
    if (order.side == Side::Buy) {
        remove_from_level(book.bids, order.price, shares, order_gone);
    } else {
        remove_from_level(book.asks, order.price, shares, order_gone);
    }
    if (order_gone) orders_.erase(it);
}

void ReferenceBook::remove(std::uint64_t ref) {
    const auto it = orders_.find(ref);
    if (it == orders_.end()) {
        ++anomalies_.unknown_ref;
        return;
    }
    const Order& order = it->second;
    SymbolBook& book = books_[order.locate];
    if (order.side == Side::Buy) {
        remove_from_level(book.bids, order.price, order.quantity, true);
    } else {
        remove_from_level(book.asks, order.price, order.quantity, true);
    }
    orders_.erase(it);
}

// ---- Queries -------------------------------------------------------------

std::optional<LevelView> ReferenceBook::best_bid(std::uint16_t locate) const {
    const auto& levels = books_[locate].bids;
    if (levels.empty()) return std::nullopt;
    const auto& [price, level] = *levels.begin();
    return LevelView{price, level.quantity, level.order_count};
}

std::optional<LevelView> ReferenceBook::best_ask(std::uint16_t locate) const {
    const auto& levels = books_[locate].asks;
    if (levels.empty()) return std::nullopt;
    const auto& [price, level] = *levels.begin();
    return LevelView{price, level.quantity, level.order_count};
}

std::vector<LevelView> ReferenceBook::bids(std::uint16_t locate, std::size_t depth) const {
    return top_levels(books_[locate].bids, depth);
}

std::vector<LevelView> ReferenceBook::asks(std::uint16_t locate, std::size_t depth) const {
    return top_levels(books_[locate].asks, depth);
}

std::optional<std::uint16_t> ReferenceBook::locate_of(std::string_view symbol) const {
    const auto it = locate_by_symbol_.find(std::string(symbol));
    if (it == locate_by_symbol_.end()) return std::nullopt;
    return it->second;
}

const Order* ReferenceBook::find_order(std::uint64_t order_ref) const {
    const auto it = orders_.find(order_ref);
    return it == orders_.end() ? nullptr : &it->second;
}

}  // namespace itch
