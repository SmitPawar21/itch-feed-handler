#pragma once
// ITCH 5.0 parser: decodes one message (or a run of length-prefixed messages)
// and hands each decoded message to a handler chosen at COMPILE time.
//
// Usage:
//   struct MyHandler : itch::NullHandler {
//       void on_add_order(const itch::AddOrder& m) noexcept { ... }
//   };
//   MyHandler h;
//   itch::parse_message(ptr, len, h);

#include <array>
#include <cstddef>
#include <cstdint>

#include "itch/endian.h"
#include "itch/messages.h"

namespace itch {

enum class ParseStatus {
    Ok,         // decoded and delivered to the handler
    Unknown,    // message type we don't handle: skipped
    Truncated,  // shorter than the spec size for its type: skipped
};

// decode(): copy one message out of the buffer into a host-order struct.
// Returns false if `len` is too short for the type. Defined in src/parser.cpp.
bool decode(const std::uint8_t* msg, std::size_t len, SystemEvent& out) noexcept;
bool decode(const std::uint8_t* msg, std::size_t len, StockDirectory& out) noexcept;
bool decode(const std::uint8_t* msg, std::size_t len, AddOrder& out) noexcept;
bool decode(const std::uint8_t* msg, std::size_t len, AddOrderMpid& out) noexcept;
bool decode(const std::uint8_t* msg, std::size_t len, OrderExecuted& out) noexcept;
bool decode(const std::uint8_t* msg, std::size_t len, OrderExecutedWithPrice& out) noexcept;
bool decode(const std::uint8_t* msg, std::size_t len, OrderCancel& out) noexcept;
bool decode(const std::uint8_t* msg, std::size_t len, OrderDelete& out) noexcept;
bool decode(const std::uint8_t* msg, std::size_t len, OrderReplace& out) noexcept;
bool decode(const std::uint8_t* msg, std::size_t len, Trade& out) noexcept;

// A handler with a do-nothing callback for every message type.
// Derive from it and redeclare only the callbacks you need. parse_message is a
// template on the DERIVED type, so `handler.on_add_order(m)` is resolved at
// compile time: the derived method hides this one if it exists, otherwise this
// empty one is called (and optimised away). No virtual functions, no vtable.
struct NullHandler {
    void on_system_event(const SystemEvent&) noexcept {}
    void on_stock_directory(const StockDirectory&) noexcept {}
    void on_add_order(const AddOrder&) noexcept {}
    void on_add_order_mpid(const AddOrderMpid&) noexcept {}
    void on_order_executed(const OrderExecuted&) noexcept {}
    void on_order_executed_with_price(const OrderExecutedWithPrice&) noexcept {}
    void on_order_cancel(const OrderCancel&) noexcept {}
    void on_order_delete(const OrderDelete&) noexcept {}
    void on_order_replace(const OrderReplace&) noexcept {}
    void on_trade(const Trade&) noexcept {}
};

// Parse ONE message. `msg` points at the message type byte (no length prefix);
// `len` is the message length taken from the length prefix.
template <class Handler>
ParseStatus parse_message(const std::uint8_t* msg, std::size_t len, Handler& handler) noexcept {
    if (len == 0) return ParseStatus::Truncated;

    // Each case: decode into a stack struct (no heap), then call the handler.
    switch (static_cast<char>(msg[0])) {
        case 'S': {
            SystemEvent m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_system_event(m);
            return ParseStatus::Ok;
        }
        case 'R': {
            StockDirectory m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_stock_directory(m);
            return ParseStatus::Ok;
        }
        case 'A': {
            AddOrder m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_add_order(m);
            return ParseStatus::Ok;
        }
        case 'F': {
            AddOrderMpid m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_add_order_mpid(m);
            return ParseStatus::Ok;
        }
        case 'E': {
            OrderExecuted m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_order_executed(m);
            return ParseStatus::Ok;
        }
        case 'C': {
            OrderExecutedWithPrice m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_order_executed_with_price(m);
            return ParseStatus::Ok;
        }
        case 'X': {
            OrderCancel m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_order_cancel(m);
            return ParseStatus::Ok;
        }
        case 'D': {
            OrderDelete m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_order_delete(m);
            return ParseStatus::Ok;
        }
        case 'U': {
            OrderReplace m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_order_replace(m);
            return ParseStatus::Ok;
        }
        case 'P': {
            Trade m;
            if (!decode(msg, len, m)) return ParseStatus::Truncated;
            handler.on_trade(m);
            return ParseStatus::Ok;
        }
        default:
            // Other ITCH types (I, L, H, Y, Q, ...) are not needed for the book.
            // The caller already knows the length, so skipping is safe.
            return ParseStatus::Unknown;
    }
}

struct ParseStats {
    std::uint64_t messages = 0;   // decoded and delivered
    std::uint64_t unknown = 0;    // skipped: type not handled
    std::uint64_t malformed = 0;  // skipped: too short for its type
    // Count per message type byte, for ALL types (including ones we skip).
    // Indexed by the raw type byte, so a lookup is one array access: no map.
    std::array<std::uint64_t, 256> by_type{};
};

// parse_message + bookkeeping: shared by the file path (parse_buffer) and the
// network path (process_packet in feed.h) so both count identically.
template <class Handler>
void parse_counted(const std::uint8_t* msg, std::size_t len, Handler& handler,
                   ParseStats& stats) noexcept {
    if (len > 0) ++stats.by_type[msg[0]];
    switch (parse_message(msg, len, handler)) {
        case ParseStatus::Ok:        ++stats.messages;  break;
        case ParseStatus::Unknown:   ++stats.unknown;   break;
        case ParseStatus::Truncated: ++stats.malformed; break;
    }
}

// Every message in an ITCH file and in a MoldUDP64 packet is preceded by a
// 2-byte big-endian length.
inline constexpr std::size_t kLengthPrefixSize = 2;

// Parse a run of length-prefixed messages: [len][msg][len][msg]...
// Returns the number of bytes consumed. Stops before an incomplete trailing
// message, so a caller reading a file in chunks keeps the leftover bytes and
// retries once more data arrives. Unknown and malformed messages are skipped
// using their length prefix, so one bad message never desynchronises the stream.
template <class Handler>
std::size_t parse_buffer(const std::uint8_t* data, std::size_t len, Handler& handler,
                         ParseStats& stats) noexcept {
    std::size_t pos = 0;
    while (len - pos >= kLengthPrefixSize) {
        const std::size_t msg_len = load_be16(data + pos);
        if (len - pos - kLengthPrefixSize < msg_len) break;  // incomplete message

        parse_counted(data + pos + kLengthPrefixSize, msg_len, handler, stats);
        pos += kLengthPrefixSize + msg_len;  // always advances: no infinite loop
    }
    return pos;
}

}  // namespace itch
