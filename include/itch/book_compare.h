#pragma once
// Differential checking: do two order books (any types with the common book
// interface) show exactly the same market? Used by the itch_diff tool and the
// randomised tests. Not hot path.

#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "itch/book_types.h"

namespace itch {

inline std::string describe_levels(const std::vector<LevelView>& levels) {
    std::string out;
    char buf[64];
    for (const auto& l : levels) {
        std::snprintf(buf, sizeof buf, " [%" PRIu32 " x%" PRIu64 " n%" PRIu32 "]", l.price,
                      l.quantity, l.order_count);
        out += buf;
    }
    return out.empty() ? " (empty)" : out;
}

// Compares best bid/ask and top-`depth` levels of one symbol.
// Returns an empty string if identical, otherwise a human-readable report.
template <class BookA, class BookB>
std::string compare_symbol(const BookA& a, const BookB& b, std::uint16_t locate,
                           std::size_t depth) {
    const auto a_bids = a.bids(locate, depth);
    const auto b_bids = b.bids(locate, depth);
    const auto a_asks = a.asks(locate, depth);
    const auto b_asks = b.asks(locate, depth);
    // best_bid/best_ask are separate code paths in a book, so check them too.
    const bool same = a_bids == b_bids && a_asks == b_asks &&
                      a.best_bid(locate) == b.best_bid(locate) &&
                      a.best_ask(locate) == b.best_ask(locate);
    if (same) return {};

    return "locate " + std::to_string(locate) + "\n  A bids:" + describe_levels(a_bids) +
           "\n  B bids:" + describe_levels(b_bids) + "\n  A asks:" + describe_levels(a_asks) +
           "\n  B asks:" + describe_levels(b_asks) + "\n";
}

// Compares every symbol in [0, num_locates) plus the live order count and the
// anomaly counters. Returns an empty string if the books are identical.
template <class BookA, class BookB>
std::string compare_books(const BookA& a, const BookB& b, std::uint32_t num_locates,
                          std::size_t depth) {
    if (a.live_orders() != b.live_orders()) {
        return "live orders differ: " + std::to_string(a.live_orders()) + " vs " +
               std::to_string(b.live_orders()) + "\n";
    }
    if (!(a.anomalies() == b.anomalies())) return "anomaly counters differ\n";
    for (std::uint32_t locate = 0; locate < num_locates; ++locate) {
        std::string diff = compare_symbol(a, b, static_cast<std::uint16_t>(locate), depth);
        if (!diff.empty()) return diff;
    }
    return {};
}

}  // namespace itch
