// itch_stats: memory-maps a NASDAQ ITCH 5.0 file, parses every message and
// prints per-type counts and parse throughput.
//
// Usage: itch_stats <file> [--counts] [--validate]
//   --counts    print only "<type> <count>" lines (diff against tools/itch_count.py)
//   --validate  after the timed pass, run a second pass that tracks every order's
//               life cycle and checks invariants (slow: uses a hash map)
//
// Exit status: 0 if every check passed, 1 otherwise, 2 on bad usage.

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

#include "itch/mapped_file.h"
#include "itch/parser.h"

namespace {

// Names for every ITCH 5.0 message type, including ones the parser skips.
const char* type_name(char type) {
    switch (type) {
        case 'S': return "System Event";
        case 'R': return "Stock Directory";
        case 'H': return "Stock Trading Action";
        case 'Y': return "Reg SHO Restriction";
        case 'L': return "Market Participant Position";
        case 'V': return "MWCB Decline Level";
        case 'W': return "MWCB Status";
        case 'K': return "IPO Quoting Period Update";
        case 'J': return "LULD Auction Collar";
        case 'h': return "Operational Halt";
        case 'A': return "Add Order";
        case 'F': return "Add Order (MPID)";
        case 'E': return "Order Executed";
        case 'C': return "Order Executed With Price";
        case 'X': return "Order Cancel";
        case 'D': return "Order Delete";
        case 'U': return "Order Replace";
        case 'P': return "Trade (non-cross)";
        case 'Q': return "Cross Trade";
        case 'B': return "Broken Trade";
        case 'I': return "NOII";
        case 'N': return "Retail Price Improvement";
        case 'O': return "Direct Listing w/ Capital Raise";
        default:  return "?";
    }
}

// 1234567 -> "1,234,567". Report formatting only, not hot path.
std::string with_commas(std::uint64_t n) {
    std::string digits = std::to_string(n);
    std::string out;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
        out += digits[i];
    }
    return out;
}

// Timed pass: only remembers the system event codes (a handful per day) so we
// can check the day's structure. Every other callback is NullHandler's no-op,
// so we measure decode + dispatch cost.
struct StatsHandler : itch::NullHandler {
    std::array<char, 32> events{};  // fixed size: no heap in the timed loop
    int num_events = 0;

    void on_system_event(const itch::SystemEvent& m) noexcept {
        if (num_events < static_cast<int>(events.size())) events[num_events++] = m.event_code;
    }
};

// --validate: a deliberately simple, independent order tracker.
// It uses std::unordered_map (heap allocation): fine for an offline check, and
// never used by the real hot path. Every order added during the day must be
// removed by an execution, cancel, delete or replace, so:
//   shares added == executed + cancelled + deleted + replaced + still live
struct LifecycleValidator : itch::NullHandler {
    std::unordered_map<std::uint64_t, std::uint32_t> live;  // order ref -> remaining shares

    std::uint64_t shares_added = 0;
    std::uint64_t shares_executed = 0;
    std::uint64_t shares_cancelled = 0;
    std::uint64_t shares_deleted = 0;
    std::uint64_t shares_replaced = 0;

    std::uint64_t unknown_ref = 0;    // E/C/X/D/U for an order we never saw added
    std::uint64_t duplicate_ref = 0;  // Add with a reference already live
    std::uint64_t over_fill = 0;      // executed/cancelled more than remaining

    void add(std::uint64_t ref, std::uint32_t shares) {
        if (!live.emplace(ref, shares).second) {
            ++duplicate_ref;
            return;
        }
        shares_added += shares;
    }

    // Take `shares` off an order; it leaves the book when nothing remains.
    void reduce(std::uint64_t ref, std::uint32_t shares, std::uint64_t& bucket) {
        const auto it = live.find(ref);
        if (it == live.end()) {
            ++unknown_ref;
            return;
        }
        if (shares > it->second) {
            ++over_fill;
            shares = it->second;
        }
        it->second -= shares;
        bucket += shares;
        if (it->second == 0) live.erase(it);
    }

    // Remove whatever is left of an order.
    void remove(std::uint64_t ref, std::uint64_t& bucket) {
        const auto it = live.find(ref);
        if (it == live.end()) {
            ++unknown_ref;
            return;
        }
        bucket += it->second;
        live.erase(it);
    }

    void on_add_order(const itch::AddOrder& m) { add(m.order_ref, m.shares); }
    void on_add_order_mpid(const itch::AddOrderMpid& m) { add(m.order_ref, m.shares); }
    void on_order_executed(const itch::OrderExecuted& m) {
        reduce(m.order_ref, m.executed_shares, shares_executed);
    }
    void on_order_executed_with_price(const itch::OrderExecutedWithPrice& m) {
        reduce(m.order_ref, m.executed_shares, shares_executed);
    }
    void on_order_cancel(const itch::OrderCancel& m) {
        reduce(m.order_ref, m.cancelled_shares, shares_cancelled);
    }
    void on_order_delete(const itch::OrderDelete& m) { remove(m.order_ref, shares_deleted); }
    void on_order_replace(const itch::OrderReplace& m) {
        remove(m.original_order_ref, shares_replaced);  // replace = delete old ...
        add(m.new_order_ref, m.shares);                 // ... + add new
    }
};

const char* ok(bool pass) { return pass ? "OK" : "FAIL"; }

int usage() {
    std::fprintf(stderr, "usage: itch_stats <file> [--counts] [--validate]\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    const char* path = nullptr;
    bool counts_only = false;
    bool validate = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--counts") == 0) {
            counts_only = true;
        } else if (std::strcmp(argv[i], "--validate") == 0) {
            validate = true;
        } else if (argv[i][0] == '-' || path != nullptr) {
            return usage();
        } else {
            path = argv[i];
        }
    }
    if (path == nullptr) return usage();

    itch::MappedFile file;
    std::string error;
    if (!file.open(path, error)) {
        std::fprintf(stderr, "itch_stats: %s: %s\n", path, error.c_str());
        return 1;
    }

    // ---- Timed pass -------------------------------------------------------
    StatsHandler handler;
    itch::ParseStats stats;
    const auto start = std::chrono::steady_clock::now();
    const std::size_t consumed = itch::parse_buffer(file.data(), file.size(), handler, stats);
    const auto stop = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(stop - start).count();

    if (counts_only) {
        for (int t = 0; t < 256; ++t) {
            if (stats.by_type[t] != 0) std::printf("%c %" PRIu64 "\n", t, stats.by_type[t]);
        }
        return consumed == file.size() ? 0 : 1;
    }

    const std::uint64_t total = stats.messages + stats.unknown + stats.malformed;
    const bool whole_file = consumed == file.size();
    bool all_ok = whole_file && stats.malformed == 0;

    std::printf("file            : %s\n", path);
    std::printf("size            : %s bytes\n", with_commas(file.size()).c_str());
    std::printf("bytes parsed    : %s  [%s: must equal size]\n", with_commas(consumed).c_str(),
                ok(whole_file));
    std::printf("messages        : %s\n", with_commas(total).c_str());
    std::printf("  decoded       : %s  (the 10 order-book types)\n",
                with_commas(stats.messages).c_str());
    std::printf("  skipped       : %s  (other types)\n", with_commas(stats.unknown).c_str());
    std::printf("  malformed     : %s  [%s: must be 0]\n", with_commas(stats.malformed).c_str(),
                ok(stats.malformed == 0));
    std::printf("parse time      : %.3f s  (steady_clock; a cold run includes disk reads)\n",
                seconds);
    std::printf("throughput      : %.2f M msg/s, %.1f MB/s, %.1f ns/msg\n",
                static_cast<double>(total) / seconds / 1e6,
                static_cast<double>(consumed) / seconds / 1e6,
                seconds * 1e9 / static_cast<double>(total));

    std::printf("system events   :");
    for (int i = 0; i < handler.num_events; ++i) std::printf(" %c", handler.events[i]);
    std::printf("  (expect O S Q M E C)\n\n");

    std::printf("type %15s  name\n", "count");
    for (int t = 0; t < 256; ++t) {
        if (stats.by_type[t] == 0) continue;
        std::printf("  %c  %15s  %s\n", t, with_commas(stats.by_type[t]).c_str(),
                    type_name(static_cast<char>(t)));
    }

    // ---- Optional validation pass ----------------------------------------
    if (validate) {
        LifecycleValidator v;
        v.live.reserve(1u << 24);  // avoid rehashing during the pass (~16M buckets)
        itch::ParseStats vstats;
        itch::parse_buffer(file.data(), file.size(), v, vstats);

        std::uint64_t live_shares = 0;
        for (const auto& entry : v.live) live_shares += entry.second;
        const std::uint64_t accounted = v.shares_executed + v.shares_cancelled +
                                        v.shares_deleted + v.shares_replaced + live_shares;
        const bool balanced = accounted == v.shares_added;

        std::printf("\norder life cycle (--validate)\n");
        std::printf("  unknown order refs   : %s  [%s: must be 0]\n",
                    with_commas(v.unknown_ref).c_str(), ok(v.unknown_ref == 0));
        std::printf("  duplicate order refs : %s  [%s: must be 0]\n",
                    with_commas(v.duplicate_ref).c_str(), ok(v.duplicate_ref == 0));
        std::printf("  over-fills           : %s  [%s: must be 0]\n",
                    with_commas(v.over_fill).c_str(), ok(v.over_fill == 0));
        std::printf("  shares added         : %s\n", with_commas(v.shares_added).c_str());
        std::printf("    executed           : %s\n", with_commas(v.shares_executed).c_str());
        std::printf("    cancelled          : %s\n", with_commas(v.shares_cancelled).c_str());
        std::printf("    deleted            : %s\n", with_commas(v.shares_deleted).c_str());
        std::printf("    replaced           : %s\n", with_commas(v.shares_replaced).c_str());
        std::printf("    still live         : %s in %s orders\n", with_commas(live_shares).c_str(),
                    with_commas(v.live.size()).c_str());
        std::printf("  share balance        : [%s: added == sum of the five above]\n",
                    ok(balanced));

        all_ok = all_ok && balanced && v.unknown_ref == 0 && v.duplicate_ref == 0 &&
                 v.over_fill == 0;
    }

    return all_ok ? 0 : 1;
}
