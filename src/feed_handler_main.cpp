// itch_feed_handler: joins a MoldUDP64 multicast feed, checks sequence numbers,
// parses ITCH 5.0 and maintains the FastBook.
//
// Usage: itch_feed_handler [options]
//   --group ADDR        multicast group                (default 239.1.1.1)
//   --port N            UDP port                       (default 30001)
//   --iface ADDR        interface to join on           (default 127.0.0.1 = loopback)
//   --rcvbuf BYTES      requested SO_RCVBUF            (default 8 MiB)
//   --idle-timeout S    exit if no packet for S seconds once data has started (default 5)
//   --symbol SYM        print this symbol's top 5 at exit (repeatable)
//
// Stops on an end-of-session packet, the idle timeout, or Ctrl-C.
// Prints "READY" once joined (scripts wait for it), and machine-readable
// summary lines at exit:
//   RECEIVED packets=P messages=M
//   GAPS count=G missing=M duplicates=D

#include <chrono>
#include <cinttypes>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <cerrno>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "itch/fast_book.h"
#include "itch/feed.h"
#include "itch/udp.h"

namespace {

// recvmmsg receives up to kBatch datagrams in ONE system call. System calls
// cost ~1 us each, so batching matters once packet rates reach 100k+/s.
constexpr int kBatch = 64;
// Bigger than kMaxMoldPacket so an oversized datagram is detectable (MSG_TRUNC)
// instead of being silently cut to fit.
constexpr std::size_t kBufferSize = 2048;

volatile std::sig_atomic_t g_stop = 0;  // set by the Ctrl-C handler
void on_sigint(int) { g_stop = 1; }

int usage() {
    std::fprintf(stderr,
                 "usage: itch_feed_handler [--group ADDR] [--port N] [--iface ADDR]\n"
                 "                         [--rcvbuf BYTES] [--idle-timeout S] [--symbol SYM]...\n");
    return 2;
}

std::string format_price(itch::Price p) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%" PRIu32 ".%04" PRIu32, p / itch::kPriceScale,
                  p % itch::kPriceScale);
    return buf;
}

}  // namespace

int main(int argc, char** argv) {
    itch::MulticastConfig net;
    int rcvbuf = 8 << 20;
    double idle_timeout = 5.0;
    std::vector<std::string> symbols;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool has_value = i + 1 < argc;
        if (arg == "--group" && has_value) net.group = argv[++i];
        else if (arg == "--port" && has_value) net.port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
        else if (arg == "--iface" && has_value) net.interface = argv[++i];
        else if (arg == "--rcvbuf" && has_value) rcvbuf = std::atoi(argv[++i]);
        else if (arg == "--idle-timeout" && has_value) idle_timeout = std::atof(argv[++i]);
        else if (arg == "--symbol" && has_value) symbols.emplace_back(argv[++i]);
        else return usage();
    }

    // ---- Startup (allocation allowed here) ----
    itch::FastBook book;  // pre-allocates everything before the first packet

    int rcvbuf_granted = 0;
    std::string error;
    const int fd = itch::open_multicast_receiver(net, rcvbuf, rcvbuf_granted, error);
    if (fd < 0) {
        std::fprintf(stderr, "itch_feed_handler: %s\n", error.c_str());
        return 1;
    }

    // Wake up every 200 ms even with no traffic, to check Ctrl-C and the idle timeout.
    timeval tv{0, 200'000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    // No SA_RESTART: a Ctrl-C makes the blocking recvmmsg return EINTR.
    struct sigaction sa{};
    sa.sa_handler = on_sigint;
    ::sigaction(SIGINT, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);

    // recvmmsg buffers: allocated once, reused for every batch.
    static std::uint8_t buffers[kBatch][kBufferSize];
    static iovec iovecs[kBatch];
    static mmsghdr msgs[kBatch];
    for (int i = 0; i < kBatch; ++i) {
        iovecs[i].iov_base = buffers[i];
        iovecs[i].iov_len = kBufferSize;
        msgs[i].msg_hdr.msg_iov = &iovecs[i];
        msgs[i].msg_hdr.msg_iovlen = 1;
    }

    std::printf("joined %s:%u on %s, SO_RCVBUF requested %d, granted %d%s\n", net.group.c_str(),
                static_cast<unsigned>(net.port), net.interface.c_str(), rcvbuf, rcvbuf_granted,
                rcvbuf_granted < rcvbuf ? " (capped by net.core.rmem_max)" : "");
    std::printf("READY\n");
    std::fflush(stdout);

    // ---- Hot loop ----
    itch::SequenceTracker tracker;
    itch::ParseStats parse_stats;
    std::uint64_t packets = 0;
    std::uint64_t malformed_packets = 0;
    std::uint64_t truncated_packets = 0;
    std::uint64_t batches = 0;
    bool end_of_session = false;
    auto last_packet = std::chrono::steady_clock::now();
    auto first_packet = last_packet;

    while (!g_stop && !end_of_session) {
        // MSG_WAITFORONE: block until at least one datagram arrives, then return
        // whatever else is already queued (up to kBatch) without waiting more.
        const int n = ::recvmmsg(fd, msgs, kBatch, MSG_WAITFORONE, nullptr);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                const double idle = std::chrono::duration<double>(
                                        std::chrono::steady_clock::now() - last_packet)
                                        .count();
                if (packets > 0 && idle > idle_timeout) {
                    std::printf("no data for %.1f s: stopping (end of session lost?)\n", idle);
                    break;
                }
                continue;
            }
            std::perror("recvmmsg");
            break;
        }
        ++batches;
        last_packet = std::chrono::steady_clock::now();
        if (packets == 0) first_packet = last_packet;

        for (int i = 0; i < n; ++i) {
            ++packets;
            if (msgs[i].msg_hdr.msg_flags & MSG_TRUNC) {  // bigger than our buffer
                ++truncated_packets;
                continue;
            }
            const auto result =
                itch::process_packet(buffers[i], msgs[i].msg_len, tracker, book, parse_stats);
            if (result.status == itch::PacketStatus::Malformed) {
                ++malformed_packets;
                continue;
            }
            // Gaps are rare, so printing here doesn't hurt the common case.
            // Only the first few are logged to keep a lossy run readable.
            if (result.decision.gap && tracker.stats().gaps <= 10) {
                std::printf("GAP: missing sequences %" PRIu64 "-%" PRIu64 " (%" PRIu64
                            " messages)\n",
                            result.decision.gap_first, result.decision.gap_last,
                            result.decision.gap_last - result.decision.gap_first + 1);
            }
            if (result.status == itch::PacketStatus::EndOfSession) end_of_session = true;
        }
    }
    ::close(fd);

    // ---- Summary ----
    const auto& seq = tracker.stats();
    const double seconds =
        std::chrono::duration<double>(last_packet - first_packet).count();
    std::printf("%s after %.2f s\n", end_of_session ? "end of session" : "stopped", seconds);
    std::printf("packets: %" PRIu64 " in %" PRIu64 " recvmmsg batches (%.1f per call), "
                "malformed %" PRIu64 ", truncated %" PRIu64 "\n",
                packets, batches, batches ? static_cast<double>(packets) / batches : 0.0,
                malformed_packets, truncated_packets);
    std::printf("messages: %" PRIu64 " delivered (%" PRIu64 " decoded, %" PRIu64
                " skipped types), %.0f msg/s\n",
                seq.delivered_messages, parse_stats.messages, parse_stats.unknown,
                seconds > 0 ? static_cast<double>(seq.delivered_messages) / seconds : 0.0);
    const auto& a = book.anomalies();
    std::printf("book: %zu live orders; unknown_ref=%" PRIu64 " (non-zero is expected after gaps:"
                " executions of orders whose add was lost)\n",
                book.live_orders(), a.unknown_ref);
    for (const auto& symbol : symbols) {
        const auto locate = book.locate_of(symbol);
        if (!locate) {
            std::printf("%s: not seen\n", symbol.c_str());
            continue;
        }
        const auto bids = book.bids(*locate, 5);
        const auto asks = book.asks(*locate, 5);
        std::printf("%s top 5:\n", symbol.c_str());
        for (std::size_t i = 0; i < 5 && (i < bids.size() || i < asks.size()); ++i) {
            std::printf("  %10s %12s | %-12s %10s\n",
                        i < bids.size() ? std::to_string(bids[i].quantity).c_str() : "",
                        i < bids.size() ? format_price(bids[i].price).c_str() : "",
                        i < asks.size() ? format_price(asks[i].price).c_str() : "",
                        i < asks.size() ? std::to_string(asks[i].quantity).c_str() : "");
        }
    }
    std::printf("RECEIVED packets=%" PRIu64 " messages=%" PRIu64 "\n", packets,
                seq.delivered_messages);
    std::printf("GAPS count=%" PRIu64 " missing=%" PRIu64 " duplicates=%" PRIu64 "\n", seq.gaps,
                seq.missing_messages, seq.duplicate_messages);
    return 0;
}
