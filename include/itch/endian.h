#pragma once
// Big-endian ("network byte order") helpers.
//
// ITCH and MoldUDP64 send every multi-byte integer most-significant byte first.
// x86 stores integers least-significant byte first, so after copying a field out
// of a packet its bytes must be reversed. We detect the host order at compile time
// instead of assuming it: on a big-endian host these helpers become no-ops.

#include <cstdint>
#include <cstring>

namespace itch {

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
inline constexpr bool kHostIsLittleEndian = true;
#elif defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
inline constexpr bool kHostIsLittleEndian = false;
#else
#error "Unknown host byte order"
#endif

// beNN(raw): `raw` holds a field's bytes exactly as they arrived on the wire
// (e.g. copied out with memcpy). Returns the value in host byte order.
// __builtin_bswapNN is a GCC/Clang builtin that compiles to one BSWAP instruction.
constexpr std::uint16_t be16(std::uint16_t raw) {
    if constexpr (kHostIsLittleEndian) return __builtin_bswap16(raw);
    else return raw;
}

constexpr std::uint32_t be32(std::uint32_t raw) {
    if constexpr (kHostIsLittleEndian) return __builtin_bswap32(raw);
    else return raw;
}

constexpr std::uint64_t be64(std::uint64_t raw) {
    if constexpr (kHostIsLittleEndian) return __builtin_bswap64(raw);
    else return raw;
}

// load_beNN(p): read a big-endian integer starting at any address, aligned or not.
// Why memcpy? Dereferencing a uint32_t* that isn't 4-byte aligned, or that points
// into a byte buffer, is undefined behaviour (misalignment + strict aliasing).
// memcpy into a local is always defined, and at -O2 GCC compiles a fixed-size
// memcpy into a single mov, so it costs nothing.
inline std::uint16_t load_be16(const std::uint8_t* p) {
    std::uint16_t raw;
    std::memcpy(&raw, p, sizeof raw);
    return be16(raw);
}

inline std::uint32_t load_be32(const std::uint8_t* p) {
    std::uint32_t raw;
    std::memcpy(&raw, p, sizeof raw);
    return be32(raw);
}

inline std::uint64_t load_be64(const std::uint8_t* p) {
    std::uint64_t raw;
    std::memcpy(&raw, p, sizeof raw);
    return be64(raw);
}

// store_beNN(p, v): write `v` big-endian at any address (used to BUILD packets).
// A byte swap is its own inverse, so the same beNN() converts host -> wire.
inline void store_be16(std::uint8_t* p, std::uint16_t value) {
    const std::uint16_t raw = be16(value);
    std::memcpy(p, &raw, sizeof raw);
}

inline void store_be64(std::uint8_t* p, std::uint64_t value) {
    const std::uint64_t raw = be64(value);
    std::memcpy(p, &raw, sizeof raw);
}

// 48-bit fields (ITCH timestamps) have no native integer type. Read them as the
// top 16 bits followed by the low 32 bits:  [b0 b1][b2 b3 b4 b5]
// (A byte-by-byte loop also works, but GCC -O2 doesn't unroll it; this compiles
// to two loads.)
inline std::uint64_t load_be48(const std::uint8_t* p) {
    const std::uint64_t high = load_be16(p);
    const std::uint64_t low = load_be32(p + 2);
    return (high << 32) | low;
}

}  // namespace itch
