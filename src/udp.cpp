#include "itch/udp.h"

#include <cerrno>
#include <cstring>

#include <arpa/inet.h>   // inet_pton, htons
#include <netinet/in.h>  // sockaddr_in, ip_mreq, IP_* options
#include <sys/socket.h>  // socket, setsockopt, bind
#include <unistd.h>      // close

namespace itch {
namespace {

// Closes `fd`, records "<what>: <errno text>", returns -1.
int fail(int fd, const char* what, std::string& error) {
    error = std::string(what) + ": " + std::strerror(errno);
    if (fd >= 0) ::close(fd);
    return -1;
}

bool parse_ipv4(const std::string& text, in_addr& out) {
    return ::inet_pton(AF_INET, text.c_str(), &out) == 1;
}

}  // namespace

int open_multicast_sender(const MulticastConfig& config, int ttl, sockaddr_in& dest,
                          std::string& error) {
    in_addr group{};
    in_addr iface{};
    if (!parse_ipv4(config.group, group) || !parse_ipv4(config.interface, iface)) {
        error = "bad IPv4 address";
        return -1;
    }

    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return fail(fd, "socket", error);

    // How many router hops the datagram may cross before being discarded.
    const unsigned char ttl_byte = static_cast<unsigned char>(ttl);
    if (::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl_byte, sizeof ttl_byte) != 0) {
        return fail(fd, "IP_MULTICAST_TTL", error);
    }

    // Deliver a copy to group members on THIS host too (needed when the feed
    // handler runs on the same machine as the replayer).
    const unsigned char loop = 1;
    if (::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop) != 0) {
        return fail(fd, "IP_MULTICAST_LOOP", error);
    }

    // Which interface multicast leaves from. Without this the kernel uses the
    // routing table (usually the default route's NIC). 127.0.0.1 = loopback.
    if (::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &iface, sizeof iface) != 0) {
        return fail(fd, "IP_MULTICAST_IF", error);
    }

    dest = sockaddr_in{};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(config.port);  // htons: host-to-network (big-endian) short
    dest.sin_addr = group;
    return fd;
}

int open_multicast_receiver(const MulticastConfig& config, int rcvbuf_bytes, int& rcvbuf_granted,
                            std::string& error) {
    in_addr group{};
    in_addr iface{};
    if (!parse_ipv4(config.group, group) || !parse_ipv4(config.interface, iface)) {
        error = "bad IPv4 address";
        return -1;
    }

    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return fail(fd, "socket", error);

    // Let several processes bind the same multicast port (e.g. a second handler,
    // or tcpdump-style tools), and allow a quick restart.
    const int one = 1;
    if (::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0) {
        return fail(fd, "SO_REUSEADDR", error);
    }

    // Bigger kernel receive queue = more slack before packets are dropped when
    // we fall behind for a moment. Set it before bind so it applies from the start.
    if (::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf_bytes, sizeof rcvbuf_bytes) != 0) {
        return fail(fd, "SO_RCVBUF", error);
    }
    socklen_t optlen = sizeof rcvbuf_granted;
    // Linux reports double the usable size (it counts bookkeeping overhead too).
    ::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf_granted, &optlen);

    // Bind to the GROUP address (not INADDR_ANY): on Linux this makes the socket
    // receive only datagrams sent to this group, not other groups on the same port.
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(config.port);
    local.sin_addr = group;
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&local), sizeof local) != 0) {
        return fail(fd, "bind", error);
    }

    // Join the group on the chosen interface. This makes the kernel (and, on a
    // real network, the switch via IGMP) start delivering the group's traffic.
    ip_mreq membership{};
    membership.imr_multiaddr = group;
    membership.imr_interface = iface;
    if (::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof membership) != 0) {
        return fail(fd, "IP_ADD_MEMBERSHIP", error);
    }
    return fd;
}

}  // namespace itch
