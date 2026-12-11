// profile_book: minimal driver for perf. Replays the first N messages of an ITCH
// file through ONE book type, with no timers or histograms in the loop.
//
// Usage: profile_book <file> [--book fast|reference] [--limit N] [--passes P] [--levels L]
//   --levels overrides FastBookConfig::levels_per_side (window-size experiments).
//
// perf integration: if PERF_CTL_FIFO is set (path of perf's control FIFO), the
// counters are enabled only around the replay passes, so file loading and the
// book's construction (a 768 MB memset for FastBook) are excluded:
//   mkfifo ctl; PERF_CTL_FIFO=ctl perf stat -D -1 --control fifo:ctl -- profile_book ...
// (-D -1 = start with counters disabled; we send "enable"/"disable".)

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>

#include <fcntl.h>
#include <unistd.h>

#include "itch/endian.h"
#include "itch/fast_book.h"
#include "itch/mapped_file.h"
#include "itch/parser.h"
#include "itch/reference_book.h"

namespace {

// Writes a command to perf's control FIFO (no-op if not running under perf).
void perf_control(int fd, const char* command) {
    if (fd < 0) return;
    const std::size_t len = std::strlen(command);
    if (::write(fd, command, len) != static_cast<ssize_t>(len)) std::perror("perf control");
}

template <class Book>
int run(const std::uint8_t* data, std::size_t len, std::uint64_t messages, int passes, int ctl,
        const itch::FastBookConfig& config) {
    double total_seconds = 0;
    for (int pass = 0; pass < passes; ++pass) {
        // Constructed while counters are off.
        std::unique_ptr<Book> book;
        if constexpr (std::is_same_v<Book, itch::FastBook>) book = std::make_unique<Book>(config);
        else book = std::make_unique<Book>();
        itch::ParseStats stats;
        perf_control(ctl, "enable\n");
        const auto t0 = std::chrono::steady_clock::now();
        itch::parse_buffer(data, len, *book, stats);
        const auto t1 = std::chrono::steady_clock::now();
        perf_control(ctl, "disable\n");
        total_seconds += std::chrono::duration<double>(t1 - t0).count();
        if (book->anomalies().unknown_ref != 0) std::fprintf(stderr, "WARNING: anomalies\n");
        if constexpr (std::is_same_v<Book, itch::FastBook>) {
            if (pass == 0) {
                const auto& st = book->stats();
                std::printf("fast book: peak orders %zu, recenters %" PRIu64
                            ", overflow adds %" PRIu64 " (%.1f%% of adds), table rebuilds %" PRIu64 "\n",
                            st.peak_orders, st.recenters, st.overflow_adds,
                            100.0 * static_cast<double>(st.overflow_adds) /
                                static_cast<double>(stats.by_type['A'] + stats.by_type['F'] +
                                                    stats.by_type['U']),
                            book->order_table_rebuilds());
            }
        }
    }
    std::printf("%d passes x %" PRIu64 " messages: %.2f M msg/s\n", passes, messages,
                static_cast<double>(messages) * passes / total_seconds / 1e6);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const char* path = nullptr;
    std::string book = "fast";
    std::uint64_t limit = 50'000'000;
    int passes = 1;
    itch::FastBookConfig config;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--book" && i + 1 < argc) book = argv[++i];
        else if (arg == "--limit" && i + 1 < argc) limit = std::strtoull(argv[++i], nullptr, 10);
        else if (arg == "--passes" && i + 1 < argc) passes = std::atoi(argv[++i]);
        else if (arg == "--levels" && i + 1 < argc) config.levels_per_side = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (arg[0] != '-' && path == nullptr) path = argv[i];
        else {
            std::fprintf(stderr, "usage: profile_book <file> [--book fast|reference] [--limit N] [--passes P] [--levels L]\n");
            return 2;
        }
    }
    if (path == nullptr) return 2;

    itch::MappedFile file;
    std::string error;
    if (!file.open(path, error)) {
        std::fprintf(stderr, "profile_book: %s\n", error.c_str());
        return 1;
    }
    // Length of the first `limit` messages, and pre-fault them into RAM.
    std::size_t pos = 0;
    std::uint64_t messages = 0;
    std::uint64_t checksum = 0;
    while (file.size() - pos >= 2 && messages < limit) {
        const std::size_t len = itch::load_be16(file.data() + pos);
        if (file.size() - pos - 2 < len) break;
        checksum += file.data()[pos + 2];
        pos += 2 + len;
        ++messages;
    }

    const char* fifo = std::getenv("PERF_CTL_FIFO");
    const int ctl = fifo ? ::open(fifo, O_WRONLY) : -1;
    std::printf("loaded %" PRIu64 " messages (checksum %" PRIu64 ")%s\n", messages, checksum,
                ctl >= 0 ? ", perf counters gated to the replay" : "");

    const int rc = book == "reference"
                       ? run<itch::ReferenceBook>(file.data(), pos, messages, passes, ctl, config)
                       : run<itch::FastBook>(file.data(), pos, messages, passes, ctl, config);
    if (ctl >= 0) ::close(ctl);
    return rc;
}
