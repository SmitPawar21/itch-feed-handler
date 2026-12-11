#pragma once
// Types shared by every order-book implementation (ReferenceBook, FastBook).
// Sharing them is what lets one test suite and one differential checker run
// against both books.

#include <cstdint>

#include "itch/messages.h"

namespace itch {

enum class Side : char { Buy = 'B', Sell = 'S' };

// Aggregate of all orders resting at one price.
// No default member initializers on purpose: that keeps Level trivially
// default-constructible, so FastBook can allocate a huge array of them without
// the constructor writing (and so committing) every page up front.
// Value-initialise with Level{} when you need zeros.
struct Level {
    std::uint64_t quantity;     // total shares
    std::uint32_t order_count;  // number of orders
};

// One row of a depth snapshot, as returned by best_bid()/bids() etc.
struct LevelView {
    Price price;
    std::uint64_t quantity;
    std::uint32_t order_count;
};

inline bool operator==(const LevelView& a, const LevelView& b) {
    return a.price == b.price && a.quantity == b.quantity && a.order_count == b.order_count;
}
inline bool operator!=(const LevelView& a, const LevelView& b) { return !(a == b); }

// A live order, as stored in a book's order table.
struct Order {
    std::uint16_t locate;  // which symbol's book it lives in
    Side side;
    Price price;
    std::uint32_t quantity;  // remaining shares
};

// Problems that a correct feed replayed from the start of day never produces.
struct BookAnomalies {
    std::uint64_t unknown_ref = 0;        // E/C/X/D/U for an order we don't have
    std::uint64_t duplicate_ref = 0;      // Add for a reference that is already live
    std::uint64_t over_fill = 0;          // execute/cancel more than remaining (asserts in Debug)
    std::uint64_t capacity_exceeded = 0;  // FastBook only: a pre-allocated limit was hit
};

inline bool operator==(const BookAnomalies& a, const BookAnomalies& b) {
    return a.unknown_ref == b.unknown_ref && a.duplicate_ref == b.duplicate_ref &&
           a.over_fill == b.over_fill && a.capacity_exceeded == b.capacity_exceeded;
}

}  // namespace itch
