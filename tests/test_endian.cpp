#include "itch/endian.h"

#include <gtest/gtest.h>

// Bytes are written in wire order (most significant first); the expected values
// are written as hex literals so the mapping byte -> digit pair is visible.

TEST(Endian, Load16) {
    const std::uint8_t b[] = {0x01, 0x02};
    EXPECT_EQ(itch::load_be16(b), 0x0102u);
}

TEST(Endian, Load32) {
    const std::uint8_t b[] = {0x01, 0x02, 0x03, 0x04};
    EXPECT_EQ(itch::load_be32(b), 0x01020304u);
}

TEST(Endian, Load48) {
    const std::uint8_t b[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
    EXPECT_EQ(itch::load_be48(b), 0x010203040506ull);
}

TEST(Endian, Load64) {
    const std::uint8_t b[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    EXPECT_EQ(itch::load_be64(b), 0x0102030405060708ull);
}

TEST(Endian, HighBitSetIsNotSignExtended) {
    const std::uint8_t b[] = {0xFF, 0xFE, 0xFD, 0xFC};
    EXPECT_EQ(itch::load_be32(b), 0xFFFEFDFCu);
}

TEST(Endian, UnalignedReadIsSafe) {
    // Read starting at an odd address. Under the Debug build UBSan would flag a
    // misaligned load here if the helpers dereferenced a uint32_t* directly.
    alignas(8) const std::uint8_t b[] = {0x00, 0xAA, 0xBB, 0xCC, 0xDD, 0x00, 0x00, 0x00, 0x00};
    EXPECT_EQ(itch::load_be32(b + 1), 0xAABBCCDDu);
    EXPECT_EQ(itch::load_be16(b + 1), 0xAABBu);
}

// Compile-time checks: be32() swaps on little-endian hosts and is a no-op on big-endian.
// (A plain conditional, not `if constexpr`: outside a template both branches of an
// `if constexpr` are still compiled, so a static_assert in the "wrong" branch would fire.)
static_assert(itch::be16(0x0102) == (itch::kHostIsLittleEndian ? 0x0201 : 0x0102));
static_assert(itch::be32(0x01020304u) ==
              (itch::kHostIsLittleEndian ? 0x04030201u : 0x01020304u));
static_assert(itch::be64(0x0102030405060708ull) ==
              (itch::kHostIsLittleEndian ? 0x0807060504030201ull : 0x0102030405060708ull));
