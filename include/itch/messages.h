#pragma once
// NASDAQ TotalView-ITCH 5.0 message definitions (order-book subset).
//
// Two layers:
//   itch::wire::*  packed structs that mirror the bytes on the wire exactly
//                  (big-endian). Only the parser (src/parser.cpp) touches them.
//   itch::*        decoded messages in host byte order. Handlers receive these.
//
// Sizes follow the ITCH 5.0 spec and EXCLUDE the 2-byte length prefix that
// precedes every message in a capture file or MoldUDP64 packet.

#include <array>
#include <cstdint>

namespace itch {

// Prices are fixed-point integers with 4 implied decimals: 1'500'000 == $150.0000.
// Keep them as integers: doubles can't represent most decimal prices exactly.
using Price = std::uint32_t;
inline constexpr Price kPriceScale = 10'000;

// Stock symbol: 8 ASCII characters, right-padded with spaces ("AAPL    ").
using Symbol = std::array<char, 8>;

// ---------------------------------------------------------------------------
// Wire layouts
// ---------------------------------------------------------------------------
namespace wire {

// __attribute__((packed)) removes all padding, so each struct's layout is exactly
// the spec's byte layout and sizeof() equals the message length.
// The price: members can sit at unaligned offsets. Reading a member *by name*
// (w.price) is safe because the compiler knows the struct is packed and emits
// unaligned-safe loads. Taking a pointer/reference to such a member is NOT safe;
// GCC warns about it (-Waddress-of-packed-member).
//
// Integer members hold the raw big-endian bytes: convert with be16/be32/be64.
// The 6-byte timestamp has no integer type, so it stays a byte array (load_be48).

struct __attribute__((packed)) Header {
    char          message_type;
    std::uint16_t stock_locate;     // per-day index of the symbol
    std::uint16_t tracking_number;  // NASDAQ internal
    std::uint8_t  timestamp[6];     // nanoseconds since midnight
};
static_assert(sizeof(Header) == 11);

struct __attribute__((packed)) SystemEvent {  // 'S'
    Header header;
    char   event_code;  // 'O' start of messages, 'Q' market open, 'C' close, ...
};
static_assert(sizeof(SystemEvent) == 12);

struct __attribute__((packed)) StockDirectory {  // 'R'
    Header        header;
    char          stock[8];
    char          market_category;
    char          financial_status;
    std::uint32_t round_lot_size;
    char          round_lots_only;
    char          issue_classification;
    char          issue_sub_type[2];
    char          authenticity;
    char          short_sale_threshold;
    char          ipo_flag;
    char          luld_tier;
    char          etp_flag;
    std::uint32_t etp_leverage_factor;
    char          inverse_indicator;
};
static_assert(sizeof(StockDirectory) == 39);

struct __attribute__((packed)) AddOrder {  // 'A'
    Header        header;
    std::uint64_t order_ref;
    char          side;  // 'B' buy, 'S' sell
    std::uint32_t shares;
    char          stock[8];
    std::uint32_t price;
};
static_assert(sizeof(AddOrder) == 36);

struct __attribute__((packed)) AddOrderMpid {  // 'F'
    Header        header;
    std::uint64_t order_ref;
    char          side;
    std::uint32_t shares;
    char          stock[8];
    std::uint32_t price;
    char          attribution[4];  // market participant ID
};
static_assert(sizeof(AddOrderMpid) == 40);

struct __attribute__((packed)) OrderExecuted {  // 'E'
    Header        header;
    std::uint64_t order_ref;
    std::uint32_t executed_shares;
    std::uint64_t match_number;
};
static_assert(sizeof(OrderExecuted) == 31);

struct __attribute__((packed)) OrderExecutedWithPrice {  // 'C'
    Header        header;
    std::uint64_t order_ref;
    std::uint32_t executed_shares;
    std::uint64_t match_number;
    char          printable;  // 'Y' / 'N': should this print to the tape?
    std::uint32_t execution_price;
};
static_assert(sizeof(OrderExecutedWithPrice) == 36);

struct __attribute__((packed)) OrderCancel {  // 'X' (partial cancel)
    Header        header;
    std::uint64_t order_ref;
    std::uint32_t cancelled_shares;
};
static_assert(sizeof(OrderCancel) == 23);

struct __attribute__((packed)) OrderDelete {  // 'D' (remove whole order)
    Header        header;
    std::uint64_t order_ref;
};
static_assert(sizeof(OrderDelete) == 19);

struct __attribute__((packed)) OrderReplace {  // 'U' (cancel + add with new ref)
    Header        header;
    std::uint64_t original_order_ref;
    std::uint64_t new_order_ref;
    std::uint32_t shares;
    std::uint32_t price;
};
static_assert(sizeof(OrderReplace) == 35);

struct __attribute__((packed)) Trade {  // 'P' (match against a hidden order)
    Header        header;
    std::uint64_t order_ref;
    char          side;
    std::uint32_t shares;
    char          stock[8];
    std::uint32_t price;
    std::uint64_t match_number;
};
static_assert(sizeof(Trade) == 44);

}  // namespace wire

// ---------------------------------------------------------------------------
// Decoded messages (host byte order, naturally aligned, safe to use anywhere)
// ---------------------------------------------------------------------------

struct Header {
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp;  // nanoseconds since midnight (48 bits used)
};

struct SystemEvent {
    Header header;
    char   event_code;
};

struct StockDirectory {
    Header               header;
    Symbol               stock;
    char                 market_category;
    char                 financial_status;
    std::uint32_t        round_lot_size;
    char                 round_lots_only;
    char                 issue_classification;
    std::array<char, 2>  issue_sub_type;
    char                 authenticity;
    char                 short_sale_threshold;
    char                 ipo_flag;
    char                 luld_tier;
    char                 etp_flag;
    std::uint32_t        etp_leverage_factor;
    char                 inverse_indicator;
};

struct AddOrder {
    Header        header;
    std::uint64_t order_ref;
    char          side;
    std::uint32_t shares;
    Symbol        stock;
    Price         price;
};

struct AddOrderMpid {
    Header              header;
    std::uint64_t       order_ref;
    char                side;
    std::uint32_t       shares;
    Symbol              stock;
    Price               price;
    std::array<char, 4> attribution;
};

struct OrderExecuted {
    Header        header;
    std::uint64_t order_ref;
    std::uint32_t executed_shares;
    std::uint64_t match_number;
};

struct OrderExecutedWithPrice {
    Header        header;
    std::uint64_t order_ref;
    std::uint32_t executed_shares;
    std::uint64_t match_number;
    char          printable;
    Price         execution_price;
};

struct OrderCancel {
    Header        header;
    std::uint64_t order_ref;
    std::uint32_t cancelled_shares;
};

struct OrderDelete {
    Header        header;
    std::uint64_t order_ref;
};

struct OrderReplace {
    Header        header;
    std::uint64_t original_order_ref;
    std::uint64_t new_order_ref;
    std::uint32_t shares;
    Price         price;
};

struct Trade {
    Header        header;
    std::uint64_t order_ref;
    char          side;
    std::uint32_t shares;
    Symbol        stock;
    Price         price;
    std::uint64_t match_number;
};

}  // namespace itch
