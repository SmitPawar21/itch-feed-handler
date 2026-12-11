#pragma once
// Tracks MoldUDP64 sequence numbers: detects gaps (lost messages) and
// duplicates (messages we already processed).
//
// UDP can lose, duplicate and (across routers) reorder packets. Each packet
// carries messages [sequence, sequence + count). We know `expected`, the next
// sequence number we need:
//   sequence == expected  -> in order: deliver everything
//   sequence >  expected  -> GAP: [expected, sequence - 1] never arrived
//   end <= expected       -> DUPLICATE: everything here was already processed
//   sequence < expected < end -> partial overlap: skip the old prefix
//
// On a gap we log it and carry on from the new sequence. A production handler
// would also request a retransmission (MoldUDP64 has a request server for that)
// and mark the affected books as unreliable until it arrives.

#include <cstdint>

namespace itch {

struct SequenceStats {
    std::uint64_t gaps = 0;                // number of gap events
    std::uint64_t missing_messages = 0;    // total messages lost in gaps
    std::uint64_t duplicate_packets = 0;   // packets that were entirely old
    std::uint64_t duplicate_messages = 0;  // old messages skipped (whole or partial packets)
    std::uint64_t delivered_messages = 0;  // new messages handed on
};

// What to do with one packet.
struct SequenceDecision {
    std::uint16_t skip = 0;     // leading messages to ignore (already seen)
    std::uint16_t deliver = 0;  // messages to process after the skipped ones
    bool gap = false;           // messages were lost before this packet
    std::uint64_t gap_first = 0;  // first missing sequence number (if gap)
    std::uint64_t gap_last = 0;   // last missing sequence number (if gap)
};

class SequenceTracker {
public:
    // MoldUDP64 sessions start at sequence number 1.
    explicit SequenceTracker(std::uint64_t first_expected = 1) : expected_(first_expected) {}

    // Classifies a packet holding messages [sequence, sequence + count).
    // Heartbeats and end-of-session packets are passed with count = 0: they
    // carry no messages but still reveal a gap if their sequence is ahead.
    SequenceDecision on_packet(std::uint64_t sequence, std::uint16_t count) noexcept {
        SequenceDecision d;
        if (sequence > expected_) {
            d.gap = true;
            d.gap_first = expected_;
            d.gap_last = sequence - 1;
            ++stats_.gaps;
            stats_.missing_messages += sequence - expected_;
            expected_ = sequence;  // give up on the missing range and move on
        }

        const std::uint64_t end = sequence + count;
        if (end <= expected_) {  // nothing new in this packet
            if (count > 0) {
                ++stats_.duplicate_packets;
                stats_.duplicate_messages += count;
            }
            d.skip = count;
            return d;
        }

        d.skip = static_cast<std::uint16_t>(expected_ - sequence);  // 0 unless partial overlap
        d.deliver = static_cast<std::uint16_t>(count - d.skip);
        stats_.duplicate_messages += d.skip;
        stats_.delivered_messages += d.deliver;
        expected_ = end;
        return d;
    }

    std::uint64_t expected() const { return expected_; }
    const SequenceStats& stats() const { return stats_; }

private:
    std::uint64_t expected_;
    SequenceStats stats_;
};

}  // namespace itch
