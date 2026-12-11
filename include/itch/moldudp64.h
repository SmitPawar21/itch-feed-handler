#pragma once
// MoldUDP64: NASDAQ's framing for sending ITCH over UDP multicast.
//
// Packet = 20-byte header + message blocks:
//   session          10 bytes  ASCII name of the trading session
//   sequence_number   8 bytes  big-endian sequence number of the FIRST message
//   message_count     2 bytes  big-endian number of messages in this packet
//   then message_count x [2-byte big-endian length][message bytes]
//
// Each MESSAGE has a sequence number (packet sequence + index in packet), so a
// receiver can tell exactly which messages it missed. Special counts:
//   0      heartbeat: no messages; sequence = next sequence to be sent
//   0xFFFF end of session; sequence = next sequence (so a lost tail is detectable)

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "itch/endian.h"

namespace itch {

inline constexpr std::size_t kMoldHeaderSize = 20;
// 1400 keeps IP(20) + UDP(8) + payload under the usual 1500-byte Ethernet MTU,
// with room to spare for tunnels/VLANs, so packets are never IP-fragmented.
inline constexpr std::size_t kMaxMoldPacket = 1400;
inline constexpr std::uint16_t kMoldHeartbeat = 0;
inline constexpr std::uint16_t kMoldEndOfSession = 0xFFFF;

using MoldSession = std::array<char, 10>;

namespace wire {
struct __attribute__((packed)) MoldHeader {
    char session[10];
    std::uint64_t sequence;  // big-endian
    std::uint16_t count;     // big-endian
};
static_assert(sizeof(MoldHeader) == kMoldHeaderSize);
}  // namespace wire

struct MoldHeader {
    MoldSession session;
    std::uint64_t sequence;
    std::uint16_t count;
};

// Decodes the header. Returns false if the datagram is shorter than a header.
inline bool parse_mold_header(const std::uint8_t* data, std::size_t len, MoldHeader& out) noexcept {
    if (len < kMoldHeaderSize) return false;
    wire::MoldHeader w;
    std::memcpy(&w, data, sizeof w);  // memcpy, not a cast: see parser.cpp
    std::memcpy(out.session.data(), w.session, sizeof w.session);
    out.sequence = be64(w.sequence);
    out.count = be16(w.count);
    return true;
}

// Builds MoldUDP64 packets in a fixed buffer (no heap). Usage:
//   while (more messages) {
//       if (!builder.add(msg, len)) { send(builder.finish()); builder.next(); builder.add(msg, len); }
//   }
class MoldPacketBuilder {
public:
    MoldPacketBuilder(const MoldSession& session, std::uint64_t first_sequence)
        : session_(session), sequence_(first_sequence) {}

    // Appends one message. Returns false if it doesn't fit: send this packet first.
    bool add(const std::uint8_t* msg, std::uint16_t len) noexcept {
        if (size_ + 2 + len > buffer_.size() || count_ == kMoldEndOfSession - 1) return false;
        store_be16(buffer_.data() + size_, len);
        std::memcpy(buffer_.data() + size_ + 2, msg, len);
        size_ += 2 + len;
        ++count_;
        return true;
    }

    // Writes the header for the messages added so far; returns the packet size.
    std::size_t finish() noexcept {
        write_header(sequence_, count_);
        return size_;
    }

    // Starts the next packet: its first message follows the last one sent.
    void next() noexcept {
        sequence_ += count_;
        count_ = 0;
        size_ = kMoldHeaderSize;
    }

    // Header-only packet telling receivers the session is over. Its sequence is
    // the next one that would have been used, so receivers can spot a lost tail.
    std::size_t end_of_session() noexcept {
        write_header(sequence_ + count_, kMoldEndOfSession);
        return kMoldHeaderSize;
    }

    const std::uint8_t* data() const { return buffer_.data(); }
    std::uint16_t count() const { return count_; }
    std::uint64_t sequence() const { return sequence_; }  // of the current packet's first message

private:
    void write_header(std::uint64_t sequence, std::uint16_t count) noexcept {
        std::memcpy(buffer_.data(), session_.data(), session_.size());
        store_be64(buffer_.data() + 10, sequence);
        store_be16(buffer_.data() + 18, count);
    }

    std::array<std::uint8_t, kMaxMoldPacket> buffer_{};
    MoldSession session_;
    std::uint64_t sequence_;
    std::uint16_t count_ = 0;
    std::size_t size_ = kMoldHeaderSize;
};

}  // namespace itch
