#pragma once
// UDP multicast socket setup (Linux). Startup code only: errors come back as
// -1 plus a message, and the returned descriptor is owned by the caller.

#include <cstdint>
#include <string>

struct sockaddr_in;

namespace itch {

struct MulticastConfig {
    std::string group = "239.1.1.1";    // 239.0.0.0/8: "administratively scoped", for private use
    std::uint16_t port = 30001;
    std::string interface = "127.0.0.1";  // local address of the NIC to send/receive on
};

// Sender: a UDP socket configured to send to the group.
//   ttl:  hops the packet may cross. 1 = stay on the local network segment.
// Multicast loopback is always enabled so a receiver on the same host gets
// the packets. Fills `dest` with the group address to pass to sendto().
int open_multicast_sender(const MulticastConfig& config, int ttl, sockaddr_in& dest,
                          std::string& error);

// Receiver: bound to the group's port and joined to the group on `interface`.
// `rcvbuf_bytes` is requested for SO_RCVBUF; the size the kernel actually
// granted is returned in `rcvbuf_granted` (Linux caps it at net.core.rmem_max).
int open_multicast_receiver(const MulticastConfig& config, int rcvbuf_bytes, int& rcvbuf_granted,
                            std::string& error);

}  // namespace itch
