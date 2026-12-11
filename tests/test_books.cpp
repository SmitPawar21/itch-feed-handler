#include <gtest/gtest.h>

#include "itch/fast_book.h"
#include "itch/reference_book.h"

// Scripted message sequences fed straight into the book's callbacks (the parser
// is tested separately). Prices are in ITCH units: 1'000'000 == $100.0000.
//
// These are TYPED tests: every test runs once per book type in BookTypes, so the
// optimised FastBook must pass exactly the same behavioural checks as the
// ReferenceBook.

namespace {

constexpr std::uint16_t kAapl = 1;
constexpr std::uint16_t kMsft = 2;

constexpr itch::Price px(std::uint32_t dollars) { return dollars * itch::kPriceScale; }

itch::Header header(std::uint16_t locate) { return itch::Header{locate, 0, 0}; }

itch::AddOrder add(std::uint64_t ref, char side, std::uint32_t shares, itch::Price price,
                   std::uint16_t locate = kAapl) {
    itch::AddOrder m{};
    m.header = header(locate);
    m.order_ref = ref;
    m.side = side;
    m.shares = shares;
    m.price = price;
    return m;
}

itch::OrderExecuted exec(std::uint64_t ref, std::uint32_t shares) {
    itch::OrderExecuted m{};
    m.order_ref = ref;
    m.executed_shares = shares;
    return m;
}

itch::OrderExecutedWithPrice exec_px(std::uint64_t ref, std::uint32_t shares, itch::Price price) {
    itch::OrderExecutedWithPrice m{};
    m.order_ref = ref;
    m.executed_shares = shares;
    m.printable = 'Y';
    m.execution_price = price;
    return m;
}

itch::OrderCancel cancel(std::uint64_t ref, std::uint32_t shares) {
    itch::OrderCancel m{};
    m.order_ref = ref;
    m.cancelled_shares = shares;
    return m;
}

itch::OrderDelete del(std::uint64_t ref) {
    itch::OrderDelete m{};
    m.order_ref = ref;
    return m;
}

itch::OrderReplace replace(std::uint64_t old_ref, std::uint64_t new_ref, std::uint32_t shares,
                           itch::Price price) {
    itch::OrderReplace m{};
    m.original_order_ref = old_ref;
    m.new_order_ref = new_ref;
    m.shares = shares;
    m.price = price;
    return m;
}

// Compact assertion for one level.
void expect_level(const std::optional<itch::LevelView>& level, itch::Price price,
                  std::uint64_t quantity, std::uint32_t orders) {
    ASSERT_TRUE(level.has_value());
    EXPECT_EQ(level->price, price);
    EXPECT_EQ(level->quantity, quantity);
    EXPECT_EQ(level->order_count, orders);
}

template <class Book>
void expect_no_anomalies(const Book& book) {
    EXPECT_EQ(book.anomalies().unknown_ref, 0u);
    EXPECT_EQ(book.anomalies().duplicate_ref, 0u);
    EXPECT_EQ(book.anomalies().over_fill, 0u);
}

// FastBook with a deliberately tiny window (16 ticks = $0.16 for $1+ prices) so
// the scripted prices below hit the overflow map and re-centring constantly.
itch::FastBookConfig small_config() {
    itch::FastBookConfig config;
    config.max_orders = 1024;
    config.max_symbols = 16;
    config.levels_per_side = 16;
    config.overflow_bytes = 1 << 20;
    return config;
}

// FastBook can't be copied or moved; C++17 guaranteed copy elision lets us
// return it by value anyway (the prvalue initialises the caller's object directly).
template <class Book>
Book make_book();
template <>
itch::ReferenceBook make_book<itch::ReferenceBook>() {
    return itch::ReferenceBook();
}
template <>
itch::FastBook make_book<itch::FastBook>() {
    return itch::FastBook(small_config());
}

}  // namespace

template <class Book>
class BookTest : public ::testing::Test {
protected:
    Book book_ = make_book<Book>();
};

using BookTypes = ::testing::Types<itch::ReferenceBook, itch::FastBook>;
TYPED_TEST_SUITE(BookTest, BookTypes);

TYPED_TEST(BookTest, EmptyBookHasNoBestPrices) {
    auto& book = this->book_;
    EXPECT_FALSE(book.best_bid(kAapl).has_value());
    EXPECT_FALSE(book.best_ask(kAapl).has_value());
    EXPECT_TRUE(book.bids(kAapl, 5).empty());
    EXPECT_EQ(book.live_orders(), 0u);
}

TYPED_TEST(BookTest, AddsSetBestBidAndAsk) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 100, px(100)));
    book.on_add_order(add(2, 'B', 200, px(101)));  // better bid: higher
    book.on_add_order(add(3, 'S', 300, px(103)));
    book.on_add_order(add(4, 'S', 400, px(102)));  // better ask: lower

    expect_level(book.best_bid(kAapl), px(101), 200, 1);
    expect_level(book.best_ask(kAapl), px(102), 400, 1);
    EXPECT_EQ(book.live_orders(), 4u);
    expect_no_anomalies(book);
}

TYPED_TEST(BookTest, OrdersAtSamePriceAggregate) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 100, px(100)));
    book.on_add_order(add(2, 'B', 250, px(100)));
    expect_level(book.best_bid(kAapl), px(100), 350, 2);
}

TYPED_TEST(BookTest, AddOrderMpidIsAnAdd) {
    auto& book = this->book_;
    itch::AddOrderMpid m{};
    m.header = header(kAapl);
    m.order_ref = 7;
    m.side = 'S';
    m.shares = 50;
    m.price = px(99);
    book.on_add_order_mpid(m);
    expect_level(book.best_ask(kAapl), px(99), 50, 1);
}

TYPED_TEST(BookTest, PartialExecutionKeepsOrder) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 300, px(100)));
    book.on_order_executed(exec(1, 100));

    expect_level(book.best_bid(kAapl), px(100), 200, 1);
    ASSERT_NE(book.find_order(1), nullptr);
    EXPECT_EQ(book.find_order(1)->quantity, 200u);
}

TYPED_TEST(BookTest, FullExecutionRemovesOrderAndEmptyLevel) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'S', 300, px(101)));
    book.on_add_order(add(2, 'S', 100, px(102)));
    book.on_order_executed(exec(1, 100));
    book.on_order_executed(exec(1, 200));  // executes the rest

    EXPECT_EQ(book.find_order(1), nullptr);
    expect_level(book.best_ask(kAapl), px(102), 100, 1);  // 101 level is gone
    EXPECT_EQ(book.asks(kAapl, 10).size(), 1u);
    expect_no_anomalies(book);
}

TYPED_TEST(BookTest, ExecutionWithPriceUsesTheOrdersRestingLevel) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 300, px(100)));
    // Executed at $99 (e.g. in a cross), but the order rests at $100.
    book.on_order_executed_with_price(exec_px(1, 100, px(99)));
    expect_level(book.best_bid(kAapl), px(100), 200, 1);
}

TYPED_TEST(BookTest, PartialCancelThenCancelRest) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 300, px(100)));
    book.on_order_cancel(cancel(1, 50));
    expect_level(book.best_bid(kAapl), px(100), 250, 1);

    book.on_order_cancel(cancel(1, 250));
    EXPECT_FALSE(book.best_bid(kAapl).has_value());
    EXPECT_EQ(book.live_orders(), 0u);
}

TYPED_TEST(BookTest, DeleteRemovesLevelOnlyWhenLastOrderLeaves) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 100, px(101)));
    book.on_add_order(add(2, 'B', 200, px(101)));
    book.on_add_order(add(3, 'B', 300, px(100)));

    book.on_order_delete(del(1));
    expect_level(book.best_bid(kAapl), px(101), 200, 1);  // level survives

    book.on_order_delete(del(2));
    expect_level(book.best_bid(kAapl), px(100), 300, 1);  // level 101 gone, next is best
    expect_no_anomalies(book);
}

TYPED_TEST(BookTest, DeleteAfterPartialExecutionRemovesRemainder) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'S', 300, px(100)));
    book.on_add_order(add(2, 'S', 100, px(100)));
    book.on_order_executed(exec(1, 120));
    book.on_order_delete(del(1));  // removes the remaining 180

    expect_level(book.best_ask(kAapl), px(100), 100, 1);
}

TYPED_TEST(BookTest, ReplaceMovesOrderToNewPriceLevel) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 300, px(100)));
    book.on_add_order(add(2, 'B', 100, px(99)));
    book.on_order_replace(replace(1, 10, 200, px(105)));

    EXPECT_EQ(book.find_order(1), nullptr);  // old ref is gone
    const itch::Order* replaced = book.find_order(10);
    ASSERT_NE(replaced, nullptr);
    EXPECT_EQ(replaced->side, itch::Side::Buy);  // inherited from the original
    EXPECT_EQ(replaced->locate, kAapl);          // inherited from the original
    EXPECT_EQ(replaced->quantity, 200u);
    EXPECT_EQ(replaced->price, px(105));

    const auto levels = book.bids(kAapl, 10);
    ASSERT_EQ(levels.size(), 2u);  // $100 level emptied and removed
    EXPECT_EQ(levels[0].price, px(105));
    EXPECT_EQ(levels[0].quantity, 200u);
    EXPECT_EQ(levels[1].price, px(99));
    expect_no_anomalies(book);
}

TYPED_TEST(BookTest, ReplaceAtSamePriceChangesQuantity) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'S', 300, px(100)));
    book.on_add_order(add(2, 'S', 100, px(100)));
    book.on_order_replace(replace(1, 11, 50, px(100)));
    expect_level(book.best_ask(kAapl), px(100), 150, 2);
}

TYPED_TEST(BookTest, DepthIsOrderedBestFirstAndLimited) {
    auto& book = this->book_;
    for (std::uint32_t i = 0; i < 7; ++i) {
        book.on_add_order(add(100 + i, 'B', 10 * (i + 1), px(90 + i)));   // bids 90..96
        book.on_add_order(add(200 + i, 'S', 10 * (i + 1), px(110 - i)));  // asks 104..110
    }

    const auto bids = book.bids(kAapl, 5);
    ASSERT_EQ(bids.size(), 5u);
    for (std::size_t i = 0; i < bids.size(); ++i) EXPECT_EQ(bids[i].price, px(96 - i));

    const auto asks = book.asks(kAapl, 5);
    ASSERT_EQ(asks.size(), 5u);
    for (std::size_t i = 0; i < asks.size(); ++i) EXPECT_EQ(asks[i].price, px(104 + i));

    EXPECT_EQ(book.bids(kAapl, 100).size(), 7u);  // asking for more than exists
}

TYPED_TEST(BookTest, SymbolsAreIndependent) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 100, px(150), kAapl));
    book.on_add_order(add(2, 'B', 200, px(400), kMsft));
    book.on_order_delete(del(1));

    EXPECT_FALSE(book.best_bid(kAapl).has_value());
    expect_level(book.best_bid(kMsft), px(400), 200, 1);
}

TYPED_TEST(BookTest, StockDirectoryMapsSymbolToLocate) {
    auto& book = this->book_;
    itch::StockDirectory m{};
    m.header = header(kMsft);
    m.stock = {'M', 'S', 'F', 'T', ' ', ' ', ' ', ' '};
    book.on_stock_directory(m);

    ASSERT_TRUE(book.locate_of("MSFT").has_value());
    EXPECT_EQ(*book.locate_of("MSFT"), kMsft);
    EXPECT_FALSE(book.locate_of("AAPL").has_value());
}

TYPED_TEST(BookTest, UnknownReferencesAreCountedAndIgnored) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 100, px(100)));
    book.on_order_executed(exec(99, 10));
    book.on_order_cancel(cancel(99, 10));
    book.on_order_delete(del(99));
    book.on_order_replace(replace(99, 100, 10, px(100)));

    EXPECT_EQ(book.anomalies().unknown_ref, 4u);
    EXPECT_EQ(book.find_order(100), nullptr);  // replace of unknown adds nothing
    expect_level(book.best_bid(kAapl), px(100), 100, 1);
}

TYPED_TEST(BookTest, DuplicateAddIsCountedAndIgnored) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 100, px(100)));
    book.on_add_order(add(1, 'B', 999, px(120)));
    EXPECT_EQ(book.anomalies().duplicate_ref, 1u);
    expect_level(book.best_bid(kAapl), px(100), 100, 1);
}

TYPED_TEST(BookTest, TradeMessageDoesNotChangeBook) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 100, px(100)));
    itch::Trade t{};
    t.order_ref = 1;  // would be wrong to treat as an execution of order 1
    t.shares = 100;
    book.on_trade(t);
    expect_level(book.best_bid(kAapl), px(100), 100, 1);
}

// GoogleTest convention: suites containing death tests end in "DeathTest" so
// they run first, before any threads exist.
template <class Book>
class BookDeathTest : public BookTest<Book> {};
TYPED_TEST_SUITE(BookDeathTest, BookTypes);

TYPED_TEST(BookDeathTest, ExecutingMoreThanRemaining) {
    auto& book = this->book_;
    book.on_add_order(add(1, 'B', 100, px(100)));
#ifdef NDEBUG
    // Release: assert is compiled out; the book clamps and records the anomaly.
    book.on_order_executed(exec(1, 150));
    EXPECT_EQ(book.anomalies().over_fill, 1u);
    EXPECT_EQ(book.find_order(1), nullptr);
    EXPECT_FALSE(book.best_bid(kAapl).has_value());
#else
    // Debug: the assert aborts the process (checked in a forked child).
    EXPECT_DEATH(book.on_order_executed(exec(1, 150)), "more than remaining");
#endif
}
