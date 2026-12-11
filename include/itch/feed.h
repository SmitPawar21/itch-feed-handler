#pragma once
// One received MoldUDP64 datagram -> sequence check -> ITCH parser -> handler.
// No sockets here, so it is unit-testable with hand-built packets.

#include <cstddef>
#include <cstdint>

#include "itch/endian.h"
#include "itch/moldudp64.h"
#include "itch/parser.h"
#include "itch/sequence_tracker.h"

namespace itch {

enum class PacketStatus {
    Ok,            // data packet (or heartbeat) processed
    EndOfSession,  // sender says the session is over
    Malformed,     // bad framing: ignored entirely, sequence state untouched
};

struct PacketResult {
    PacketStatus status = PacketStatus::Ok;
    MoldHeader header{};
    SequenceDecision decision{};  // check decision.gap to log gaps
};

template <class Handler>
PacketResult process_packet(const std::uint8_t* data, std::size_t len, SequenceTracker& tracker,
                            Handler& handler, ParseStats& stats) noexcept {
    PacketResult result;
    if (!parse_mold_header(data, len, result.header)) {
        result.status = PacketStatus::Malformed;
        return result;
    }
    const MoldHeader& h = result.header;

    if (h.count == kMoldEndOfSession) {
        // No messages, but its sequence = next expected, so a lost tail shows up as a gap.
        result.decision = tracker.on_packet(h.sequence, 0);
        result.status = PacketStatus::EndOfSession;
        return result;
    }

    // Pass 1: validate framing BEFORE changing any state. A packet that claims
    // more messages than it holds is dropped whole; trusting part of it would
    // advance the expected sequence past messages we never processed.
    std::size_t pos = kMoldHeaderSize;
    for (std::uint16_t i = 0; i < h.count; ++i) {
        if (len - pos < kLengthPrefixSize) {
            result.status = PacketStatus::Malformed;
            return result;
        }
        const std::size_t msg_len = load_be16(data + pos);
        if (len - pos - kLengthPrefixSize < msg_len) {
            result.status = PacketStatus::Malformed;
            return result;
        }
        pos += kLengthPrefixSize + msg_len;
    }

    // Sequence check, then pass 2: deliver the new messages (skip old ones).
    result.decision = tracker.on_packet(h.sequence, h.count);
    pos = kMoldHeaderSize;
    for (std::uint16_t i = 0; i < h.count; ++i) {
        const std::size_t msg_len = load_be16(data + pos);
        if (i >= result.decision.skip) {
            parse_counted(data + pos + kLengthPrefixSize, msg_len, handler, stats);
        }
        pos += kLengthPrefixSize + msg_len;
    }
    return result;
}

}  // namespace itch
