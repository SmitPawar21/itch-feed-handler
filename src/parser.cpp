#include "itch/parser.h"

#include <cstring>
#include <type_traits>

#include "itch/endian.h"

namespace itch {
namespace {

// Copy the first sizeof(Wire) bytes of a message into a wire struct.
// Why not `reinterpret_cast<const Wire*>(msg)`? Reading through that pointer
// breaks C++'s strict-aliasing / object-lifetime rules (no Wire object exists at
// that address): undefined behaviour, even if it usually "works". memcpy is always
// defined, and GCC turns a fixed-size memcpy into a few register moves.
// The caller must have checked that len >= sizeof(Wire).
template <class Wire>
Wire load(const std::uint8_t* msg) noexcept {
    static_assert(std::is_trivially_copyable_v<Wire>, "memcpy requires a trivially copyable type");
    Wire w;
    std::memcpy(&w, msg, sizeof(Wire));
    return w;
}

// Copy a fixed-size char field (symbol, MPID) into a std::array.
// Binding a reference to a packed `char[N]` member is fine: char has alignment 1.
template <std::size_t N>
std::array<char, N> copy_chars(const char (&src)[N]) noexcept {
    std::array<char, N> out;
    std::memcpy(out.data(), src, N);
    return out;
}

// wire::Header is itself packed (alignment 1), so a reference to it is safe.
Header decode_header(const wire::Header& w) noexcept {
    Header h;
    h.stock_locate = be16(w.stock_locate);
    h.tracking_number = be16(w.tracking_number);
    h.timestamp = load_be48(w.timestamp);
    return h;
}

}  // namespace

// Each decode(): reject short input, memcpy into the wire struct, then convert
// field by field. `len >= size` rather than `==` lets a future spec revision append
// fields without breaking us.

bool decode(const std::uint8_t* msg, std::size_t len, SystemEvent& out) noexcept {
    if (len < sizeof(wire::SystemEvent)) return false;
    const auto w = load<wire::SystemEvent>(msg);
    out.header = decode_header(w.header);
    out.event_code = w.event_code;
    return true;
}

bool decode(const std::uint8_t* msg, std::size_t len, StockDirectory& out) noexcept {
    if (len < sizeof(wire::StockDirectory)) return false;
    const auto w = load<wire::StockDirectory>(msg);
    out.header = decode_header(w.header);
    out.stock = copy_chars(w.stock);
    out.market_category = w.market_category;
    out.financial_status = w.financial_status;
    out.round_lot_size = be32(w.round_lot_size);
    out.round_lots_only = w.round_lots_only;
    out.issue_classification = w.issue_classification;
    out.issue_sub_type = copy_chars(w.issue_sub_type);
    out.authenticity = w.authenticity;
    out.short_sale_threshold = w.short_sale_threshold;
    out.ipo_flag = w.ipo_flag;
    out.luld_tier = w.luld_tier;
    out.etp_flag = w.etp_flag;
    out.etp_leverage_factor = be32(w.etp_leverage_factor);
    out.inverse_indicator = w.inverse_indicator;
    return true;
}

bool decode(const std::uint8_t* msg, std::size_t len, AddOrder& out) noexcept {
    if (len < sizeof(wire::AddOrder)) return false;
    const auto w = load<wire::AddOrder>(msg);
    out.header = decode_header(w.header);
    out.order_ref = be64(w.order_ref);
    out.side = w.side;
    out.shares = be32(w.shares);
    out.stock = copy_chars(w.stock);
    out.price = be32(w.price);
    return true;
}

bool decode(const std::uint8_t* msg, std::size_t len, AddOrderMpid& out) noexcept {
    if (len < sizeof(wire::AddOrderMpid)) return false;
    const auto w = load<wire::AddOrderMpid>(msg);
    out.header = decode_header(w.header);
    out.order_ref = be64(w.order_ref);
    out.side = w.side;
    out.shares = be32(w.shares);
    out.stock = copy_chars(w.stock);
    out.price = be32(w.price);
    out.attribution = copy_chars(w.attribution);
    return true;
}

bool decode(const std::uint8_t* msg, std::size_t len, OrderExecuted& out) noexcept {
    if (len < sizeof(wire::OrderExecuted)) return false;
    const auto w = load<wire::OrderExecuted>(msg);
    out.header = decode_header(w.header);
    out.order_ref = be64(w.order_ref);
    out.executed_shares = be32(w.executed_shares);
    out.match_number = be64(w.match_number);
    return true;
}

bool decode(const std::uint8_t* msg, std::size_t len, OrderExecutedWithPrice& out) noexcept {
    if (len < sizeof(wire::OrderExecutedWithPrice)) return false;
    const auto w = load<wire::OrderExecutedWithPrice>(msg);
    out.header = decode_header(w.header);
    out.order_ref = be64(w.order_ref);
    out.executed_shares = be32(w.executed_shares);
    out.match_number = be64(w.match_number);
    out.printable = w.printable;
    out.execution_price = be32(w.execution_price);
    return true;
}

bool decode(const std::uint8_t* msg, std::size_t len, OrderCancel& out) noexcept {
    if (len < sizeof(wire::OrderCancel)) return false;
    const auto w = load<wire::OrderCancel>(msg);
    out.header = decode_header(w.header);
    out.order_ref = be64(w.order_ref);
    out.cancelled_shares = be32(w.cancelled_shares);
    return true;
}

bool decode(const std::uint8_t* msg, std::size_t len, OrderDelete& out) noexcept {
    if (len < sizeof(wire::OrderDelete)) return false;
    const auto w = load<wire::OrderDelete>(msg);
    out.header = decode_header(w.header);
    out.order_ref = be64(w.order_ref);
    return true;
}

bool decode(const std::uint8_t* msg, std::size_t len, OrderReplace& out) noexcept {
    if (len < sizeof(wire::OrderReplace)) return false;
    const auto w = load<wire::OrderReplace>(msg);
    out.header = decode_header(w.header);
    out.original_order_ref = be64(w.original_order_ref);
    out.new_order_ref = be64(w.new_order_ref);
    out.shares = be32(w.shares);
    out.price = be32(w.price);
    return true;
}

bool decode(const std::uint8_t* msg, std::size_t len, Trade& out) noexcept {
    if (len < sizeof(wire::Trade)) return false;
    const auto w = load<wire::Trade>(msg);
    out.header = decode_header(w.header);
    out.order_ref = be64(w.order_ref);
    out.side = w.side;
    out.shares = be32(w.shares);
    out.stock = copy_chars(w.stock);
    out.price = be32(w.price);
    out.match_number = be64(w.match_number);
    return true;
}

}  // namespace itch
