#include <gtest/gtest.h>

#include <random>
#include <vector>

#include "itch/book_compare.h"
#include "itch/fast_book.h"
#include "itch/order_table.h"
#include "itch/reference_book.h"

// Behaviour shared with ReferenceBook is covered by the typed tests in
// test_books.cpp. This file tests what is specific to the optimised book: the
// order table, the price window, and a randomised differential test.

namespace {

constexpr itch::Price px(std::uint32_t dollars) { return dollars * itch::kPriceScale; }

itch::Order order(std::uint32_t qty) { return itch::Order{1, itch::Side::Buy, px(100), qty}; }

itch::FastBookConfig tiny_config() {
    itch::FastBookConfig config;
    config.max_orders = 512;
    config.max_symbols = 4;
    config.levels_per_side = 16;  // $0.16 window for $1+ prices: forces slow paths
    config.overflow_bytes = 4 << 20;
    return config;
}

itch::AddOrder add(std::uint64_t ref, char side, std::uint32_t shares, itch::Price price,
                   std::uint16_t locate = 1) {
    itch::AddOrder m{};
    m.header.stock_locate = locate;
    m.order_ref = ref;
    m.side = side;
    m.shares = shares;
    m.price = price;
    return m;
}

}  // namespace

// ---- OrderTable --------------------------------------------------------------

TEST(OrderTable, InsertFindErase) {
    itch::OrderTable table(8);
    EXPECT_EQ(table.capacity(), 16u);  // power of two >= 2 * 8
    EXPECT_EQ(table.insert(42, order(100)), itch::OrderTable::InsertResult::Inserted);
    ASSERT_NE(table.find(42), nullptr);
    EXPECT_EQ(table.find(42)->quantity, 100u);
    EXPECT_EQ(table.find(43), nullptr);

    table.find(42)->quantity = 60;  // updates go through the returned pointer
    EXPECT_EQ(table.find(42)->quantity, 60u);

    EXPECT_TRUE(table.erase(42));
    EXPECT_FALSE(table.erase(42));
    EXPECT_EQ(table.find(42), nullptr);
    EXPECT_EQ(table.size(), 0u);
}

TEST(OrderTable, DuplicateIsRejected) {
    itch::OrderTable table(8);
    EXPECT_EQ(table.insert(1, order(100)), itch::OrderTable::InsertResult::Inserted);
    EXPECT_EQ(table.insert(1, order(999)), itch::OrderTable::InsertResult::Duplicate);
    EXPECT_EQ(table.find(1)->quantity, 100u);
}

TEST(OrderTable, FullAtConfiguredCapacity) {
    itch::OrderTable table(8);  // capacity 16, so at most 8 live entries
    for (std::uint64_t ref = 1; ref <= 8; ++ref) {
        ASSERT_EQ(table.insert(ref, order(1)), itch::OrderTable::InsertResult::Inserted);
    }
    EXPECT_EQ(table.insert(9, order(1)), itch::OrderTable::InsertResult::Full);
}

TEST(OrderTable, LookupProbesPastTombstones) {
    itch::OrderTable table(8);
    // Find three keys that hash to the same home slot, so they form one probe chain.
    std::vector<std::uint64_t> same;
    const std::size_t target = table.home_slot(1);
    for (std::uint64_t ref = 1; same.size() < 3; ++ref) {
        if (table.home_slot(ref) == target) same.push_back(ref);
    }
    for (auto ref : same) table.insert(ref, order(static_cast<std::uint32_t>(ref)));

    // Erasing the MIDDLE key must leave a tombstone, not an empty slot,
    // otherwise the lookup for the third key would stop early and miss it.
    EXPECT_TRUE(table.erase(same[1]));
    EXPECT_EQ(table.tombstones(), 1u);
    ASSERT_NE(table.find(same[2]), nullptr);
    EXPECT_EQ(table.find(same[2])->quantity, same[2]);

    // Re-inserting reuses the tombstone.
    EXPECT_EQ(table.insert(same[1], order(7)), itch::OrderTable::InsertResult::Inserted);
    EXPECT_EQ(table.tombstones(), 0u);
}

TEST(OrderTable, ChurnTriggersRebuildAndKeepsEntries) {
    itch::OrderTable table(64);  // capacity 128
    // Keep ~60 live keys and delete them in RANDOM order, like real order flow.
    // Tombstones then pile up in places new keys don't probe through, until
    // live + tombstones crosses 3/4 of capacity and forces a rebuild.
    // (Deleting in insertion order wouldn't: each insert would just reuse the
    // tombstone the previous delete left behind.)
    std::mt19937_64 rng(7);
    std::vector<std::uint64_t> live;
    std::uint64_t next_ref = 1;
    for (int step = 0; step < 100'000; ++step) {
        if (live.size() < 60) {
            ASSERT_EQ(table.insert(next_ref, order(1)), itch::OrderTable::InsertResult::Inserted);
            live.push_back(next_ref++);
        } else {
            const std::size_t i = rng() % live.size();
            ASSERT_TRUE(table.erase(live[i]));
            live[i] = live.back();
            live.pop_back();
        }
    }
    EXPECT_GT(table.rebuilds(), 0u);
    EXPECT_EQ(table.size(), live.size());
    for (auto ref : live) EXPECT_NE(table.find(ref), nullptr) << ref;
}

// ---- Price window ------------------------------------------------------------

TEST(FastBook, FarWorsePriceGoesToOverflowWithoutRecentering) {
    itch::FastBook book(tiny_config());
    book.on_add_order(add(1, 'B', 100, px(100)));
    book.on_add_order(add(2, 'B', 50, px(1)));  // far below the touch

    EXPECT_EQ(book.stats().recenters, 0u);
    EXPECT_EQ(book.stats().overflow_adds, 1u);
    const auto bids = book.bids(1, 5);
    ASSERT_EQ(bids.size(), 2u);
    EXPECT_EQ(bids[0].price, px(100));  // merge of window + overflow is ordered
    EXPECT_EQ(bids[1].price, px(1));
}

TEST(FastBook, NewBestOutsideWindowRecenters) {
    itch::FastBook book(tiny_config());
    book.on_add_order(add(1, 'B', 100, px(100)));
    book.on_add_order(add(2, 'B', 200, px(120)));  // market moved up $20

    EXPECT_EQ(book.stats().recenters, 1u);
    ASSERT_TRUE(book.best_bid(1).has_value());
    EXPECT_EQ(book.best_bid(1)->price, px(120));
    EXPECT_EQ(book.bids(1, 5).size(), 2u);  // $100 now lives in overflow

    // Removing the $100 order (in overflow) and then the $120 one (in window)
    // must leave a consistent, empty book.
    itch::OrderDelete d{};
    d.order_ref = 1;
    book.on_order_delete(d);
    d.order_ref = 2;
    book.on_order_delete(d);
    EXPECT_FALSE(book.best_bid(1).has_value());
}

TEST(FastBook, OffTickPriceUsesOverflow) {
    itch::FastBook book(tiny_config());
    book.on_add_order(add(1, 'S', 100, px(100)));
    book.on_add_order(add(2, 'S', 100, px(100) - 50));  // $99.9950: sub-penny, not on the grid
    ASSERT_TRUE(book.best_ask(1).has_value());
    EXPECT_EQ(book.best_ask(1)->price, px(100) - 50);
}

TEST(FastBook, CapacityLimitsAreCountedNotCrashed) {
    itch::FastBookConfig config = tiny_config();
    config.max_orders = 8;
    itch::FastBook book(config);
    book.on_add_order(add(1, 'B', 1, px(10), /*locate=*/7));  // locate >= max_symbols (4)
    for (std::uint64_t ref = 100; ref < 100 + 9; ++ref) book.on_add_order(add(ref, 'B', 1, px(10)));
    EXPECT_EQ(book.anomalies().capacity_exceeded, 2u);  // bad locate + 9th order
    EXPECT_EQ(book.live_orders(), 8u);
}

// ---- Randomised differential test ---------------------------------------------
// Random but valid message sequences go to both books; after EVERY message
// the full top of book of every symbol must match. The tiny window and table
// make the rare paths (overflow, re-centre, table rebuild) happen constantly.

TEST(FastBookDifferential, RandomSequencesMatchReference) {
    for (std::uint64_t seed = 1; seed <= 4; ++seed) {
        itch::ReferenceBook ref;
        itch::FastBook fast(tiny_config());
        std::mt19937_64 rng(seed);
        auto rand_int = [&](std::uint64_t n) { return rng() % n; };  // 0..n-1

        // Per-symbol "market" that drifts: locate 1 ~$150, 2 ~$0.50 (sub-penny), 3 ~$1.
        std::int64_t mid[4] = {0, 1'500'000, 5'000, 10'000};
        std::vector<std::uint64_t> live;
        std::uint64_t next_ref = 1;

        auto random_price = [&](std::uint16_t locate, char side) -> itch::Price {
            const std::int64_t tick = mid[locate] >= 10'000 ? 100 : 1;
            mid[locate] = std::max<std::int64_t>(200, mid[locate] + (static_cast<std::int64_t>(rand_int(5)) - 2) * tick);
            const std::int64_t dir = side == 'B' ? -1 : 1;
            std::int64_t p = mid[locate] + dir * static_cast<std::int64_t>(rand_int(30)) * tick;
            const auto r = rand_int(100);
            if (r < 8) p = side == 'B' ? p / 3 : p * 3;  // far away
            else if (r < 12) p += 37;                    // off the tick grid
            return static_cast<itch::Price>(std::max<std::int64_t>(1, p));
        };
        auto forget_if_gone = [&](std::size_t index) {
            if (ref.find_order(live[index]) == nullptr) {
                live[index] = live.back();
                live.pop_back();
            }
        };

        for (int step = 0; step < 20'000; ++step) {
            const auto op = rand_int(100);
            if (live.empty() || (op < 40 && live.size() < 400)) {
                const auto locate = static_cast<std::uint16_t>(1 + rand_int(3));
                const char side = rand_int(2) ? 'B' : 'S';
                const auto m = add(next_ref, side, static_cast<std::uint32_t>(1 + rand_int(1000)),
                                   random_price(locate, side), locate);
                ref.on_add_order(m);
                fast.on_add_order(m);
                live.push_back(next_ref++);
            } else {
                const std::size_t index = rand_int(live.size());
                const std::uint64_t order_ref = live[index];
                const itch::Order current = *ref.find_order(order_ref);
                const std::uint32_t qty = rand_int(3) == 0
                                              ? current.quantity
                                              : static_cast<std::uint32_t>(1 + rand_int(current.quantity));
                if (op < 55) {
                    itch::OrderExecuted m{};
                    m.order_ref = order_ref;
                    m.executed_shares = qty;
                    ref.on_order_executed(m);
                    fast.on_order_executed(m);
                } else if (op < 70) {
                    itch::OrderCancel m{};
                    m.order_ref = order_ref;
                    m.cancelled_shares = qty;
                    ref.on_order_cancel(m);
                    fast.on_order_cancel(m);
                } else if (op < 85) {
                    itch::OrderDelete m{};
                    m.order_ref = order_ref;
                    ref.on_order_delete(m);
                    fast.on_order_delete(m);
                } else {
                    itch::OrderReplace m{};
                    m.original_order_ref = order_ref;
                    m.new_order_ref = next_ref++;
                    m.shares = static_cast<std::uint32_t>(1 + rand_int(1000));
                    m.price = random_price(current.locate, static_cast<char>(current.side));
                    ref.on_order_replace(m);
                    fast.on_order_replace(m);
                    live.push_back(m.new_order_ref);
                }
                forget_if_gone(index);
            }

            const std::string diff = itch::compare_books(ref, fast, 4, 10);
            ASSERT_EQ(diff, "") << "seed " << seed << ", step " << step;
        }

        // Prove the rare paths were actually exercised.
        EXPECT_GT(fast.stats().recenters, 100u) << "seed " << seed;
        EXPECT_GT(fast.stats().overflow_adds, 100u) << "seed " << seed;
        EXPECT_GT(fast.order_table_rebuilds(), 0u) << "seed " << seed;
        EXPECT_EQ(fast.anomalies().capacity_exceeded, 0u);
    }
}
