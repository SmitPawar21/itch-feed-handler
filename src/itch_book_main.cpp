// itch_book: replays an ITCH 5.0 file through an L3 book and prints the final
// top-of-book depth for the requested symbols.
//
// Usage: itch_book <file> [--book fast|reference] [--depth N] [SYMBOL ...]
//        (defaults: --book fast, depth 5, symbols AAPL MSFT)
//
// The replay and printing code is a template over the book type, so both books
// run exactly the same code: only the book differs.
//
// Exit status: 0 if the replay produced no book anomalies, 1 otherwise, 2 on bad usage.

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "itch/fast_book.h"
#include "itch/mapped_file.h"
#include "itch/parser.h"
#include "itch/reference_book.h"

namespace {

// 1'501'200 -> "150.1200" (4 implied decimals). Integer maths only.
std::string format_price(itch::Price p) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%" PRIu32 ".%04" PRIu32, p / itch::kPriceScale,
                  p % itch::kPriceScale);
    return buf;
}

template <class Book>
void print_book(const Book& book, const std::string& symbol, std::size_t depth) {
    const auto locate = book.locate_of(symbol);
    if (!locate) {
        std::printf("\n%s: not in this file's stock directory\n", symbol.c_str());
        return;
    }

    const auto bids = book.bids(*locate, depth);
    const auto asks = book.asks(*locate, depth);

    std::printf("\n%s (stock locate %u)\n", symbol.c_str(), static_cast<unsigned>(*locate));
    std::printf("  %7s %10s %12s | %-12s %10s %7s\n", "orders", "shares", "BID", "ASK", "shares",
                "orders");
    for (std::size_t i = 0; i < depth; ++i) {
        if (i >= bids.size() && i >= asks.size()) break;
        if (i < bids.size()) {
            std::printf("  %7" PRIu32 " %10" PRIu64 " %12s", bids[i].order_count,
                        bids[i].quantity, format_price(bids[i].price).c_str());
        } else {
            std::printf("  %7s %10s %12s", "", "", "");
        }
        std::printf(" | ");
        if (i < asks.size()) {
            std::printf("%-12s %10" PRIu64 " %7" PRIu32, format_price(asks[i].price).c_str(),
                        asks[i].quantity, asks[i].order_count);
        }
        std::printf("\n");
    }
    if (bids.empty() && asks.empty()) std::printf("  (empty book)\n");

    if (!bids.empty() && !asks.empty()) {
        // Signed: after the close the book can be locked or even crossed.
        const long long spread =
            static_cast<long long>(asks[0].price) - static_cast<long long>(bids[0].price);
        std::printf("  spread: %lld (= $%.4f)\n", spread,
                    static_cast<double>(spread) / itch::kPriceScale);  // display only
    }
}

template <class Book>
void print_extra_stats(const Book&) {}  // ReferenceBook has no slow-path counters

void print_extra_stats(const itch::FastBook& book) {
    const auto& s = book.stats();
    std::printf("fast book: peak orders %zu, recenters %" PRIu64 ", overflow adds %" PRIu64
                ", order-table rebuilds %" PRIu64 "\n",
                s.peak_orders, s.recenters, s.overflow_adds, book.order_table_rebuilds());
}

// Replays the whole file into `book` and prints the result. Returns the exit status.
template <class Book>
int replay_and_print(Book& book, const itch::MappedFile& file, std::size_t depth,
                     const std::vector<std::string>& symbols) {
    itch::ParseStats stats;
    const auto start = std::chrono::steady_clock::now();
    const std::size_t consumed = itch::parse_buffer(file.data(), file.size(), book, stats);
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    const std::uint64_t total = stats.messages + stats.unknown + stats.malformed;
    const auto& a = book.anomalies();
    std::printf("replayed %" PRIu64 " messages in %.2f s (%.2f M msg/s)%s\n", total, seconds,
                static_cast<double>(total) / seconds / 1e6,
                consumed == file.size() ? "" : "  WARNING: file not fully parsed");
    std::printf("live orders at end: %zu\n", book.live_orders());
    std::printf("anomalies: unknown_ref=%" PRIu64 " duplicate_ref=%" PRIu64 " over_fill=%" PRIu64
                " capacity_exceeded=%" PRIu64 "  (all must be 0)\n",
                a.unknown_ref, a.duplicate_ref, a.over_fill, a.capacity_exceeded);
    print_extra_stats(book);

    for (const auto& symbol : symbols) print_book(book, symbol, depth);

    const bool ok = consumed == file.size() && a.unknown_ref == 0 && a.duplicate_ref == 0 &&
                    a.over_fill == 0 && a.capacity_exceeded == 0;
    return ok ? 0 : 1;
}

int usage() {
    std::fprintf(stderr,
                 "usage: itch_book <file> [--book fast|reference] [--depth N] [SYMBOL ...]\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    const char* path = nullptr;
    std::size_t depth = 5;
    std::vector<std::string> symbols;
    std::string book_type = "fast";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--book") == 0 && i + 1 < argc) {
            book_type = argv[++i];
        } else if (std::strcmp(argv[i], "--depth") == 0 && i + 1 < argc) {
            depth = static_cast<std::size_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (argv[i][0] == '-') {
            return usage();
        } else if (path == nullptr) {
            path = argv[i];
        } else {
            symbols.emplace_back(argv[i]);
        }
    }
    if (path == nullptr || depth == 0) return usage();
    if (book_type != "fast" && book_type != "reference") return usage();
    if (symbols.empty()) symbols = {"AAPL", "MSFT"};

    itch::MappedFile file;
    std::string error;
    if (!file.open(path, error)) {
        std::fprintf(stderr, "itch_book: %s: %s\n", path, error.c_str());
        return 1;
    }

    std::printf("book: %s\n", book_type.c_str());
    if (book_type == "reference") {
        itch::ReferenceBook book;
        return replay_and_print(book, file, depth, symbols);
    }
    itch::FastBook book;  // default FastBookConfig
    return replay_and_print(book, file, depth, symbols);
}
