// itch_diff: differential test of FastBook against ReferenceBook on a real file.
//
// Every message is applied to BOTH books. Every N messages (a checkpoint), and
// at the end, the best bid/ask and top-5 depth of EVERY stock locate, the live
// order count and the anomaly counters must be identical. The first difference
// is printed and the tool exits 1.
//
// Usage: itch_diff <file> [--every N]      (default N = 1,000,000)

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "itch/book_compare.h"
#include "itch/endian.h"
#include "itch/fast_book.h"
#include "itch/mapped_file.h"
#include "itch/parser.h"
#include "itch/reference_book.h"

namespace {

constexpr std::uint32_t kAllLocates = 65536;  // stock locate is 16 bits
constexpr std::size_t kDepth = 5;

int usage() {
    std::fprintf(stderr, "usage: itch_diff <file> [--every N]\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    const char* path = nullptr;
    std::uint64_t every = 1'000'000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--every") == 0 && i + 1 < argc) {
            every = std::strtoull(argv[++i], nullptr, 10);
        } else if (argv[i][0] == '-' || path != nullptr) {
            return usage();
        } else {
            path = argv[i];
        }
    }
    if (path == nullptr || every == 0) return usage();

    itch::MappedFile file;
    std::string error;
    if (!file.open(path, error)) {
        std::fprintf(stderr, "itch_diff: %s: %s\n", path, error.c_str());
        return 1;
    }

    itch::ReferenceBook reference;
    itch::FastBook fast;  // default FastBookConfig: the configuration being proven

    const auto start = std::chrono::steady_clock::now();
    std::uint64_t messages = 0;
    std::uint64_t checkpoints = 0;

    // Check both books; on a mismatch print it and say where we are.
    auto check = [&]() -> bool {
        ++checkpoints;
        const std::string diff = itch::compare_books(reference, fast, kAllLocates, kDepth);
        if (diff.empty()) return true;
        std::printf("MISMATCH after message %" PRIu64 " (checkpoint %" PRIu64 "):\n%s", messages,
                    checkpoints, diff.c_str());
        return false;
    };

    // Same framing loop as parse_buffer, but one message at a time so we can
    // feed two handlers and stop at checkpoints.
    const std::uint8_t* data = file.data();
    const std::size_t size = file.size();
    std::size_t pos = 0;
    while (size - pos >= itch::kLengthPrefixSize) {
        const std::size_t len = itch::load_be16(data + pos);
        if (size - pos - itch::kLengthPrefixSize < len) break;
        const std::uint8_t* msg = data + pos + itch::kLengthPrefixSize;
        itch::parse_message(msg, len, reference);
        itch::parse_message(msg, len, fast);
        pos += itch::kLengthPrefixSize + len;

        if (++messages % every == 0) {
            if (!check()) return 1;
            if (checkpoints % 20 == 0) {
                std::printf("  %" PRIu64 " messages, %" PRIu64 " checkpoints OK, %zu live orders\n",
                            messages, checkpoints, reference.live_orders());
                std::fflush(stdout);
            }
        }
    }
    if (!check()) return 1;  // final state

    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const auto& s = fast.stats();
    std::printf("IDENTICAL: %" PRIu64 " messages, %" PRIu64
                " checkpoints x %u locates x top-%zu, %.1f s\n",
                messages, checkpoints, kAllLocates, kDepth, seconds);
    std::printf("fast book: peak orders %zu, recenters %" PRIu64 ", overflow adds %" PRIu64
                ", order-table rebuilds %" PRIu64 "\n",
                s.peak_orders, s.recenters, s.overflow_adds, fast.order_table_rebuilds());
    if (pos != size) {
        std::printf("WARNING: %zu trailing bytes not parsed\n", size - pos);
        return 1;
    }
    return 0;
}
