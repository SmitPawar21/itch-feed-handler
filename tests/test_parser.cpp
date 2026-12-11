#include "itch/parser.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <string>
#include <vector>

// Every test message is a hand-written byte array in wire order, with one comment
// per field, so the big-endian layout can be checked against the spec by eye.
//
// Values are chosen so a missing byte swap is obvious: e.g. shares = 300 is
// 00 00 01 2C on the wire; read without a swap it would be 0x2C010000.
//
// Common header used by every message (after the type byte):
//   stock_locate    01 02              -> 0x0102 = 258
//   tracking_number 03 04              -> 0x0304 = 772
//   timestamp       12 34 56 78 9A BC  -> 0x123456789ABC ns (~5.56 h after midnight)

namespace {

constexpr std::uint16_t kLocate = 0x0102;
constexpr std::uint16_t kTracking = 0x0304;
constexpr std::uint64_t kTimestamp = 0x123456789ABCull;

#define HDR 0x01, 0x02, 0x03, 0x04, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC

const std::uint8_t kSystemEvent[] = {
    'S', HDR,
    'O',  // event_code: start of messages
};

const std::uint8_t kStockDirectory[] = {
    'R', HDR,
    'M', 'S', 'F', 'T', ' ', ' ', ' ', ' ',  // stock
    'Q',                                     // market_category: NASDAQ Global Select
    'N',                                     // financial_status: normal
    0x00, 0x00, 0x00, 0x64,                  // round_lot_size = 100
    'N',                                     // round_lots_only
    'C',                                     // issue_classification: common stock
    'Z', ' ',                                // issue_sub_type
    'P',                                     // authenticity: production
    'N',                                     // short_sale_threshold
    ' ',                                     // ipo_flag
    '1',                                     // luld_tier
    'N',                                     // etp_flag
    0x00, 0x00, 0x00, 0x03,                  // etp_leverage_factor = 3
    'N',                                     // inverse_indicator
};

const std::uint8_t kAddOrder[] = {
    'A', HDR,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,  // order_ref
    'B',                                             // side
    0x00, 0x00, 0x01, 0x2C,                          // shares = 300
    'A', 'A', 'P', 'L', ' ', ' ', ' ', ' ',          // stock
    0x00, 0x16, 0xE3, 0x60,                          // price = 1'500'000 -> $150.0000
};

const std::uint8_t kAddOrderMpid[] = {
    'F', HDR,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,  // order_ref
    'S',                                             // side
    0x00, 0x00, 0x01, 0x2C,                          // shares = 300
    'A', 'A', 'P', 'L', ' ', ' ', ' ', ' ',          // stock
    0x00, 0x16, 0xE3, 0x60,                          // price = $150.0000
    'G', 'S', 'C', 'O',                              // attribution
};

const std::uint8_t kOrderExecuted[] = {
    'E', HDR,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,  // order_ref
    0x00, 0x00, 0x00, 0x64,                          // executed_shares = 100
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xE2, 0x40,  // match_number = 123456
};

const std::uint8_t kOrderExecutedWithPrice[] = {
    'C', HDR,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,  // order_ref
    0x00, 0x00, 0x00, 0x64,                          // executed_shares = 100
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xE2, 0x40,  // match_number = 123456
    'Y',                                             // printable
    0x00, 0xBC, 0x61, 0x4E,                          // execution_price = 12'345'678 -> $1234.5678
};

const std::uint8_t kOrderCancel[] = {
    'X', HDR,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,  // order_ref
    0x00, 0x00, 0x00, 0x32,                          // cancelled_shares = 50
};

const std::uint8_t kOrderDelete[] = {
    'D', HDR,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,  // order_ref
};

const std::uint8_t kOrderReplace[] = {
    'U', HDR,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,  // original_order_ref
    0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,  // new_order_ref
    0x00, 0x00, 0x00, 0xC8,                          // shares = 200
    0x00, 0x16, 0xE3, 0x60,                          // price = $150.0000
};

const std::uint8_t kTrade[] = {
    'P', HDR,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,  // order_ref
    'S',                                             // side
    0x00, 0x00, 0x03, 0xE8,                          // shares = 1000
    'A', 'A', 'P', 'L', ' ', ' ', ' ', ' ',          // stock
    0x00, 0xBC, 0x61, 0x4E,                          // price = $1234.5678
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xE2, 0x40,  // match_number = 123456
};

#undef HDR

// Records the last message of each type and how many callbacks fired in total.
struct Recorder : itch::NullHandler {
    int calls = 0;
    itch::SystemEvent system_event{};
    itch::StockDirectory stock_directory{};
    itch::AddOrder add_order{};
    itch::AddOrderMpid add_order_mpid{};
    itch::OrderExecuted order_executed{};
    itch::OrderExecutedWithPrice order_executed_with_price{};
    itch::OrderCancel order_cancel{};
    itch::OrderDelete order_delete{};
    itch::OrderReplace order_replace{};
    itch::Trade trade{};

    void on_system_event(const itch::SystemEvent& m) noexcept { ++calls; system_event = m; }
    void on_stock_directory(const itch::StockDirectory& m) noexcept { ++calls; stock_directory = m; }
    void on_add_order(const itch::AddOrder& m) noexcept { ++calls; add_order = m; }
    void on_add_order_mpid(const itch::AddOrderMpid& m) noexcept { ++calls; add_order_mpid = m; }
    void on_order_executed(const itch::OrderExecuted& m) noexcept { ++calls; order_executed = m; }
    void on_order_executed_with_price(const itch::OrderExecutedWithPrice& m) noexcept {
        ++calls;
        order_executed_with_price = m;
    }
    void on_order_cancel(const itch::OrderCancel& m) noexcept { ++calls; order_cancel = m; }
    void on_order_delete(const itch::OrderDelete& m) noexcept { ++calls; order_delete = m; }
    void on_order_replace(const itch::OrderReplace& m) noexcept { ++calls; order_replace = m; }
    void on_trade(const itch::Trade& m) noexcept { ++calls; trade = m; }
};

template <std::size_t N>
std::string str(const std::array<char, N>& a) {
    return std::string(a.data(), N);
}

void expect_header(const itch::Header& h) {
    EXPECT_EQ(h.stock_locate, kLocate);
    EXPECT_EQ(h.tracking_number, kTracking);
    EXPECT_EQ(h.timestamp, kTimestamp);
}

template <std::size_t N>
itch::ParseStatus parse(const std::uint8_t (&buf)[N], Recorder& r) {
    return itch::parse_message(buf, N, r);
}

// Appends [2-byte big-endian length][message] to a stream.
void append_prefixed(std::vector<std::uint8_t>& out, const std::uint8_t* msg, std::size_t n) {
    out.push_back(static_cast<std::uint8_t>(n >> 8));
    out.push_back(static_cast<std::uint8_t>(n & 0xFF));
    out.insert(out.end(), msg, msg + n);
}

}  // namespace

// ---- Test buffers match the spec sizes (guards against typos in the arrays) ----

TEST(ParserBuffers, SizesMatchSpec) {
    EXPECT_EQ(sizeof(kSystemEvent), 12u);
    EXPECT_EQ(sizeof(kStockDirectory), 39u);
    EXPECT_EQ(sizeof(kAddOrder), 36u);
    EXPECT_EQ(sizeof(kAddOrderMpid), 40u);
    EXPECT_EQ(sizeof(kOrderExecuted), 31u);
    EXPECT_EQ(sizeof(kOrderExecutedWithPrice), 36u);
    EXPECT_EQ(sizeof(kOrderCancel), 23u);
    EXPECT_EQ(sizeof(kOrderDelete), 19u);
    EXPECT_EQ(sizeof(kOrderReplace), 35u);
    EXPECT_EQ(sizeof(kTrade), 44u);
}

// ---- One test per message type: every field checked ----

TEST(Parser, SystemEvent) {
    Recorder r;
    ASSERT_EQ(parse(kSystemEvent, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    expect_header(r.system_event.header);
    EXPECT_EQ(r.system_event.event_code, 'O');
}

TEST(Parser, StockDirectory) {
    Recorder r;
    ASSERT_EQ(parse(kStockDirectory, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    const auto& m = r.stock_directory;
    expect_header(m.header);
    EXPECT_EQ(str(m.stock), "MSFT    ");
    EXPECT_EQ(m.market_category, 'Q');
    EXPECT_EQ(m.financial_status, 'N');
    EXPECT_EQ(m.round_lot_size, 100u);
    EXPECT_EQ(m.round_lots_only, 'N');
    EXPECT_EQ(m.issue_classification, 'C');
    EXPECT_EQ(str(m.issue_sub_type), "Z ");
    EXPECT_EQ(m.authenticity, 'P');
    EXPECT_EQ(m.short_sale_threshold, 'N');
    EXPECT_EQ(m.ipo_flag, ' ');
    EXPECT_EQ(m.luld_tier, '1');
    EXPECT_EQ(m.etp_flag, 'N');
    EXPECT_EQ(m.etp_leverage_factor, 3u);
    EXPECT_EQ(m.inverse_indicator, 'N');
}

TEST(Parser, AddOrder) {
    Recorder r;
    ASSERT_EQ(parse(kAddOrder, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    const auto& m = r.add_order;
    expect_header(m.header);
    EXPECT_EQ(m.order_ref, 0x0102030405060708ull);
    EXPECT_EQ(m.side, 'B');
    EXPECT_EQ(m.shares, 300u);
    EXPECT_EQ(str(m.stock), "AAPL    ");
    EXPECT_EQ(m.price, 1'500'000u);
}

TEST(Parser, AddOrderMpid) {
    Recorder r;
    ASSERT_EQ(parse(kAddOrderMpid, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    const auto& m = r.add_order_mpid;
    expect_header(m.header);
    EXPECT_EQ(m.order_ref, 0x0102030405060708ull);
    EXPECT_EQ(m.side, 'S');
    EXPECT_EQ(m.shares, 300u);
    EXPECT_EQ(str(m.stock), "AAPL    ");
    EXPECT_EQ(m.price, 1'500'000u);
    EXPECT_EQ(str(m.attribution), "GSCO");
}

TEST(Parser, OrderExecuted) {
    Recorder r;
    ASSERT_EQ(parse(kOrderExecuted, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    const auto& m = r.order_executed;
    expect_header(m.header);
    EXPECT_EQ(m.order_ref, 0x0102030405060708ull);
    EXPECT_EQ(m.executed_shares, 100u);
    EXPECT_EQ(m.match_number, 123456u);
}

TEST(Parser, OrderExecutedWithPrice) {
    Recorder r;
    ASSERT_EQ(parse(kOrderExecutedWithPrice, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    const auto& m = r.order_executed_with_price;
    expect_header(m.header);
    EXPECT_EQ(m.order_ref, 0x0102030405060708ull);
    EXPECT_EQ(m.executed_shares, 100u);
    EXPECT_EQ(m.match_number, 123456u);
    EXPECT_EQ(m.printable, 'Y');
    EXPECT_EQ(m.execution_price, 12'345'678u);
}

TEST(Parser, OrderCancel) {
    Recorder r;
    ASSERT_EQ(parse(kOrderCancel, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    const auto& m = r.order_cancel;
    expect_header(m.header);
    EXPECT_EQ(m.order_ref, 0x0102030405060708ull);
    EXPECT_EQ(m.cancelled_shares, 50u);
}

TEST(Parser, OrderDelete) {
    Recorder r;
    ASSERT_EQ(parse(kOrderDelete, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    expect_header(r.order_delete.header);
    EXPECT_EQ(r.order_delete.order_ref, 0x0102030405060708ull);
}

TEST(Parser, OrderReplace) {
    Recorder r;
    ASSERT_EQ(parse(kOrderReplace, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    const auto& m = r.order_replace;
    expect_header(m.header);
    EXPECT_EQ(m.original_order_ref, 0x0102030405060708ull);
    EXPECT_EQ(m.new_order_ref, 0x1112131415161718ull);
    EXPECT_EQ(m.shares, 200u);
    EXPECT_EQ(m.price, 1'500'000u);
}

TEST(Parser, Trade) {
    Recorder r;
    ASSERT_EQ(parse(kTrade, r), itch::ParseStatus::Ok);
    ASSERT_EQ(r.calls, 1);
    const auto& m = r.trade;
    expect_header(m.header);
    EXPECT_EQ(m.order_ref, 0x0102030405060708ull);
    EXPECT_EQ(m.side, 'S');
    EXPECT_EQ(m.shares, 1000u);
    EXPECT_EQ(str(m.stock), "AAPL    ");
    EXPECT_EQ(m.price, 12'345'678u);
    EXPECT_EQ(m.match_number, 123456u);
}

// ---- Price scaling: 4 implied decimals ----

TEST(Parser, PriceScaling) {
    Recorder r;
    ASSERT_EQ(parse(kAddOrder, r), itch::ParseStatus::Ok);
    EXPECT_EQ(r.add_order.price / itch::kPriceScale, 150u);  // dollars
    EXPECT_EQ(r.add_order.price % itch::kPriceScale, 0u);    // ten-thousandths

    ASSERT_EQ(parse(kOrderExecutedWithPrice, r), itch::ParseStatus::Ok);
    EXPECT_EQ(r.order_executed_with_price.execution_price / itch::kPriceScale, 1234u);
    EXPECT_EQ(r.order_executed_with_price.execution_price % itch::kPriceScale, 5678u);
}

// ---- Error handling ----

TEST(Parser, UnknownTypeIsSkipped) {
    const std::uint8_t msg[] = {'Z', 0x00, 0x01, 0x02};
    Recorder r;
    EXPECT_EQ(itch::parse_message(msg, sizeof(msg), r), itch::ParseStatus::Unknown);
    EXPECT_EQ(r.calls, 0);
}

TEST(Parser, ShortMessageIsTruncated) {
    Recorder r;
    // One byte short of a full Add Order.
    EXPECT_EQ(itch::parse_message(kAddOrder, sizeof(kAddOrder) - 1, r),
              itch::ParseStatus::Truncated);
    EXPECT_EQ(itch::parse_message(kAddOrder, 0, r), itch::ParseStatus::Truncated);
    EXPECT_EQ(r.calls, 0);
}

TEST(Parser, ParsesAtUnalignedAddress) {
    // Put the message at an odd offset. UBSan (Debug build) would report any
    // misaligned load the parser performed.
    std::vector<std::uint8_t> buf(1 + sizeof(kTrade));
    std::copy(std::begin(kTrade), std::end(kTrade), buf.begin() + 1);
    Recorder r;
    ASSERT_EQ(itch::parse_message(buf.data() + 1, sizeof(kTrade), r), itch::ParseStatus::Ok);
    EXPECT_EQ(r.trade.match_number, 123456u);
}

// ---- Length-prefixed streams ----

TEST(ParseBuffer, SkipsUnknownAndStopsBeforePartialMessage) {
    const std::uint8_t unknown[] = {'Z', 0xAA, 0xBB};
    std::vector<std::uint8_t> stream;
    append_prefixed(stream, kSystemEvent, sizeof(kSystemEvent));  // 2 + 12
    append_prefixed(stream, unknown, sizeof(unknown));            // 2 + 3
    append_prefixed(stream, kOrderDelete, sizeof(kOrderDelete));  // 2 + 19
    const std::size_t complete = stream.size();                   // 40
    // Partial Add Order: full length prefix, but only 10 of its 36 bytes.
    stream.push_back(0x00);
    stream.push_back(0x24);
    stream.insert(stream.end(), kAddOrder, kAddOrder + 10);

    Recorder r;
    itch::ParseStats stats;
    const std::size_t consumed = itch::parse_buffer(stream.data(), stream.size(), r, stats);

    EXPECT_EQ(consumed, complete);
    EXPECT_EQ(complete, 40u);
    EXPECT_EQ(stats.messages, 2u);
    EXPECT_EQ(stats.unknown, 1u);
    EXPECT_EQ(stats.malformed, 0u);
    EXPECT_EQ(r.calls, 2);
    // Per-type counts include skipped types but not the incomplete trailing message.
    EXPECT_EQ(stats.by_type['S'], 1u);
    EXPECT_EQ(stats.by_type['Z'], 1u);
    EXPECT_EQ(stats.by_type['D'], 1u);
    EXPECT_EQ(stats.by_type['A'], 0u);
    EXPECT_EQ(r.system_event.event_code, 'O');
    EXPECT_EQ(r.order_delete.order_ref, 0x0102030405060708ull);
}

TEST(ParseBuffer, MalformedMessageIsSkippedAndParsingContinues) {
    std::vector<std::uint8_t> stream;
    append_prefixed(stream, kAddOrder, 5);  // claims to be 'A' but only 5 bytes long
    append_prefixed(stream, kOrderCancel, sizeof(kOrderCancel));

    Recorder r;
    itch::ParseStats stats;
    const std::size_t consumed = itch::parse_buffer(stream.data(), stream.size(), r, stats);

    EXPECT_EQ(consumed, stream.size());
    EXPECT_EQ(stats.malformed, 1u);
    EXPECT_EQ(stats.messages, 1u);
    EXPECT_EQ(r.order_cancel.cancelled_shares, 50u);
}

TEST(ParseBuffer, ZeroLengthMessageDoesNotLoopForever) {
    const std::uint8_t stream[] = {0x00, 0x00, 0x00, 0x00};
    Recorder r;
    itch::ParseStats stats;
    EXPECT_EQ(itch::parse_buffer(stream, sizeof(stream), r, stats), 4u);
    EXPECT_EQ(stats.malformed, 2u);
}

TEST(ParseBuffer, LoneLengthByteIsNotConsumed) {
    const std::uint8_t stream[] = {0x00};
    Recorder r;
    itch::ParseStats stats;
    EXPECT_EQ(itch::parse_buffer(stream, sizeof(stream), r, stats), 0u);
}
