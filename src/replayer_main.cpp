// itch_replayer: reads an ITCH 5.0 file and publishes it over UDP multicast in
// MoldUDP64 packets, like NASDAQ's real feed.
//
// Usage: itch_replayer <file> [options]
//   --group ADDR       multicast group            (default 239.1.1.1)
//   --port N           UDP port                   (default 30001)
//   --iface ADDR       local interface address    (default 127.0.0.1 = loopback)
//   --ttl N            multicast TTL              (default 1)
//   --rate N           messages/second, 0 = as fast as possible (default 0)
//   --limit N          stop after N messages      (default: whole file)
//   --drop-every N     don't send every Nth packet (gap-detection testing)
//   --session NAME     MoldUDP64 session name     (default "ITCHREPLAY")
//
// The last lines of output are machine-readable (scripts/run_local.sh uses them):
//   SENT packets=P messages=M
//   DROPPED packets=P messages=M

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "itch/endian.h"
#include "itch/mapped_file.h"
#include "itch/moldudp64.h"
#include "itch/parser.h"
#include "itch/udp.h"

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: itch_replayer <file> [--group ADDR] [--port N] [--iface ADDR] [--ttl N]\n"
                 "                     [--rate MSGS_PER_SEC] [--limit N] [--drop-every N]\n"
                 "                     [--session NAME]\n");
    return 2;
}

// Sends one datagram. On a fast local run the kernel's send queue can fill up
// (ENOBUFS); back off briefly and retry instead of losing the packet.
bool send_datagram(int fd, const std::uint8_t* data, std::size_t len, const sockaddr_in& dest) {
    for (;;) {
        const ssize_t sent = ::sendto(fd, data, len, 0, reinterpret_cast<const sockaddr*>(&dest),
                                      sizeof dest);
        if (sent == static_cast<ssize_t>(len)) return true;
        if (sent < 0 && (errno == ENOBUFS || errno == EAGAIN || errno == EINTR)) {
            std::this_thread::sleep_for(std::chrono::microseconds(50));
            continue;
        }
        std::perror("sendto");
        return false;
    }
}

}  // namespace

int main(int argc, char** argv) {
    const char* path = nullptr;
    itch::MulticastConfig net;
    int ttl = 1;
    std::uint64_t rate = 0;
    std::uint64_t limit = 0;
    std::uint64_t drop_every = 0;
    std::string session_name = "ITCHREPLAY";

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool has_value = i + 1 < argc;
        if (arg == "--group" && has_value) net.group = argv[++i];
        else if (arg == "--port" && has_value) net.port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
        else if (arg == "--iface" && has_value) net.interface = argv[++i];
        else if (arg == "--ttl" && has_value) ttl = std::atoi(argv[++i]);
        else if (arg == "--rate" && has_value) rate = std::strtoull(argv[++i], nullptr, 10);
        else if (arg == "--limit" && has_value) limit = std::strtoull(argv[++i], nullptr, 10);
        else if (arg == "--drop-every" && has_value) drop_every = std::strtoull(argv[++i], nullptr, 10);
        else if (arg == "--session" && has_value) session_name = argv[++i];
        else if (arg[0] == '-' || path != nullptr) return usage();
        else path = argv[i];
    }
    if (path == nullptr) return usage();

    itch::MappedFile file;
    std::string error;
    if (!file.open(path, error)) {
        std::fprintf(stderr, "itch_replayer: %s: %s\n", path, error.c_str());
        return 1;
    }

    sockaddr_in dest{};
    const int fd = itch::open_multicast_sender(net, ttl, dest, error);
    if (fd < 0) {
        std::fprintf(stderr, "itch_replayer: %s\n", error.c_str());
        return 1;
    }

    // Session names are 10 ASCII characters, space-padded.
    itch::MoldSession session;
    session.fill(' ');
    std::memcpy(session.data(), session_name.data(), std::min(session_name.size(), session.size()));
    itch::MoldPacketBuilder builder(session, 1);  // MoldUDP64 sequences start at 1

    std::printf("replaying %s to %s:%u via %s, rate %s, drop every %" PRIu64 " packet(s)\n", path,
                net.group.c_str(), static_cast<unsigned>(net.port), net.interface.c_str(),
                rate ? (std::to_string(rate) + " msg/s").c_str() : "max", drop_every);

    std::uint64_t messages = 0;          // messages taken from the file
    std::uint64_t packets = 0;           // data packets built (sent + dropped)
    std::uint64_t sent_packets = 0;
    std::uint64_t dropped_packets = 0;
    std::uint64_t dropped_messages = 0;
    const auto start = std::chrono::steady_clock::now();

    // Finishes the current packet and sends it (or deliberately drops it).
    auto flush = [&]() -> bool {
        if (builder.count() == 0) return true;
        const std::size_t size = builder.finish();
        ++packets;

        // Rate limiting: the first message of this packet is due at
        // start + (messages already sent) / rate. Sleep until then.
        if (rate > 0) {
            const std::uint64_t before = messages - builder.count();
            const auto due = start + std::chrono::nanoseconds(before * 1'000'000'000ull / rate);
            std::this_thread::sleep_until(due);
        }

        if (drop_every > 0 && packets % drop_every == 0) {
            ++dropped_packets;
            dropped_messages += builder.count();
            if (dropped_packets <= 5) {
                std::printf("  dropping packet %" PRIu64 ": sequences %" PRIu64 "-%" PRIu64 "\n",
                            packets, builder.sequence(), builder.sequence() + builder.count() - 1);
            }
        } else {
            if (!send_datagram(fd, builder.data(), size, dest)) return false;
            ++sent_packets;
        }
        builder.next();
        return true;
    };

    // Walk the file's [length][message] records and pack them into packets.
    const std::uint8_t* data = file.data();
    const std::size_t size = file.size();
    std::size_t pos = 0;
    while (size - pos >= itch::kLengthPrefixSize && (limit == 0 || messages < limit)) {
        const std::uint16_t len = itch::load_be16(data + pos);
        if (size - pos - itch::kLengthPrefixSize < len) break;  // truncated tail
        const std::uint8_t* msg = data + pos + itch::kLengthPrefixSize;
        if (!builder.add(msg, len)) {  // packet full: send it, start a new one
            if (!flush()) return 1;
            if (!builder.add(msg, len)) {
                std::fprintf(stderr, "itch_replayer: message of %u bytes can't fit a packet\n", len);
                return 1;
            }
        }
        ++messages;
        pos += itch::kLengthPrefixSize + len;
    }
    if (!flush()) return 1;

    // End of session, sent a few times because any single UDP packet can be lost.
    const std::size_t eos_size = builder.end_of_session();
    for (int i = 0; i < 3; ++i) {
        send_datagram(fd, builder.data(), eos_size, dest);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ::close(fd);

    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("done in %.2f s (%.0f msg/s)\n", seconds, static_cast<double>(messages) / seconds);
    std::printf("SENT packets=%" PRIu64 " messages=%" PRIu64 "\n", sent_packets,
                messages - dropped_messages);
    std::printf("DROPPED packets=%" PRIu64 " messages=%" PRIu64 "\n", dropped_packets,
                dropped_messages);
    return 0;
}
