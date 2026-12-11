#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include "itch/endian.h"
#include "itch/feed.h"
#include "itch/moldudp64.h"
#include "itch/sequence_tracker.h"

namespace {

const itch::MoldSession kSession = {'S', 'E', 'S', 'S', 'I', 'O', 'N', '0', '0', '1'};

// A minimal valid ITCH Order Delete ('D', 19 bytes) whose order_ref = `ref`.
std::vector<std::uint8_t> delete_msg(std::uint64_t ref) {
    std::vector<std::uint8_t> m(19, 0);
    m[0] = 'D';
    itch::store_be64(m.data() + 11, ref);
    return m;
}

// Records the order refs of the deletes it receives, in order.
struct DeleteRecorder : itch::NullHandler {
    std::vector<std::uint64_t> refs;
    void on_order_delete(const itch::OrderDelete& m) { refs.push_back(m.order_ref); }
};

// Builds one packet with deletes for refs [first_ref, first_ref + n), with
// MoldUDP64 sequence `seq`. Uses order ref == sequence number so tests can see
// exactly which messages were delivered.
std::vector<std::uint8_t> packet(std::uint64_t seq, int n) {
    itch::MoldPacketBuilder b(kSession, seq);
    for (int i = 0; i < n; ++i) {
        const auto m = delete_msg(seq + static_cast<std::uint64_t>(i));
        EXPECT_TRUE(b.add(m.data(), static_cast<std::uint16_t>(m.size())));
    }
    const std::size_t size = b.finish();
    return std::vector<std::uint8_t>(b.data(), b.data() + size);
}

}  // namespace

// ---- MoldUDP64 builder / header ------------------------------------------------

TEST(MoldUdp64, HeaderLayoutIsBigEndian) {
    const auto p = packet(0x0102030405060708ull, 2);
    ASSERT_EQ(p.size(), 20u + 2 * (2 + 19));
    EXPECT_EQ(std::memcmp(p.data(), "SESSION001", 10), 0);
    const std::uint8_t expected_seq[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    EXPECT_EQ(std::memcmp(p.data() + 10, expected_seq, 8), 0);
    EXPECT_EQ(p[18], 0x00);  // count = 2, big-endian
    EXPECT_EQ(p[19], 0x02);
    EXPECT_EQ(p[20], 0x00);  // first block length = 19
    EXPECT_EQ(p[21], 19);
    EXPECT_EQ(p[22], 'D');

    itch::MoldHeader h;
    ASSERT_TRUE(itch::parse_mold_header(p.data(), p.size(), h));
    EXPECT_EQ(h.session, kSession);
    EXPECT_EQ(h.sequence, 0x0102030405060708ull);
    EXPECT_EQ(h.count, 2u);
}

TEST(MoldUdp64, ShortDatagramIsNotAHeader) {
    const std::uint8_t tiny[10] = {};
    itch::MoldHeader h;
    EXPECT_FALSE(itch::parse_mold_header(tiny, sizeof tiny, h));
}

TEST(MoldUdp64, PacketsStayWithinSizeLimitAndSequencesContinue) {
    itch::MoldPacketBuilder b(kSession, 1);
    const auto m = delete_msg(1);
    int added = 0;
    while (b.add(m.data(), 19)) ++added;
    // (1400 - 20) / (2 + 19) = 65 whole blocks fit.
    EXPECT_EQ(added, 65);
    EXPECT_LE(b.finish(), itch::kMaxMoldPacket);

    b.next();
    EXPECT_EQ(b.sequence(), 66u);  // next packet starts after the 65 messages
    EXPECT_EQ(b.count(), 0u);
}

TEST(MoldUdp64, EndOfSessionCarriesNextSequence) {
    itch::MoldPacketBuilder b(kSession, 10);
    const auto m = delete_msg(1);
    b.add(m.data(), 19);
    b.add(m.data(), 19);  // messages 10 and 11
    const std::size_t size = b.end_of_session();
    itch::MoldHeader h;
    ASSERT_TRUE(itch::parse_mold_header(b.data(), size, h));
    EXPECT_EQ(h.count, itch::kMoldEndOfSession);
    EXPECT_EQ(h.sequence, 12u);
}

// ---- SequenceTracker ---------------------------------------------------------

TEST(SequenceTracker, InOrderPacketsDeliverEverything) {
    itch::SequenceTracker t;
    auto d = t.on_packet(1, 5);
    EXPECT_FALSE(d.gap);
    EXPECT_EQ(d.skip, 0u);
    EXPECT_EQ(d.deliver, 5u);
    d = t.on_packet(6, 3);
    EXPECT_EQ(d.deliver, 3u);
    EXPECT_EQ(t.expected(), 9u);
    EXPECT_EQ(t.stats().gaps, 0u);
}

TEST(SequenceTracker, GapReportsMissingRange) {
    itch::SequenceTracker t;
    t.on_packet(1, 5);              // 1..5
    const auto d = t.on_packet(11, 2);  // 6..10 lost
    EXPECT_TRUE(d.gap);
    EXPECT_EQ(d.gap_first, 6u);
    EXPECT_EQ(d.gap_last, 10u);
    EXPECT_EQ(d.deliver, 2u);
    EXPECT_EQ(t.expected(), 13u);
    EXPECT_EQ(t.stats().gaps, 1u);
    EXPECT_EQ(t.stats().missing_messages, 5u);
}

TEST(SequenceTracker, DuplicatePacketIsSkipped) {
    itch::SequenceTracker t;
    t.on_packet(1, 5);
    const auto d = t.on_packet(1, 5);  // replayed
    EXPECT_FALSE(d.gap);
    EXPECT_EQ(d.deliver, 0u);
    EXPECT_EQ(t.stats().duplicate_packets, 1u);
    EXPECT_EQ(t.stats().duplicate_messages, 5u);
    EXPECT_EQ(t.expected(), 6u);
}

TEST(SequenceTracker, PartialOverlapDeliversOnlyNewMessages) {
    itch::SequenceTracker t;
    t.on_packet(1, 5);                 // 1..5
    const auto d = t.on_packet(4, 4);  // 4..7: 4,5 old, 6,7 new
    EXPECT_EQ(d.skip, 2u);
    EXPECT_EQ(d.deliver, 2u);
    EXPECT_EQ(t.expected(), 8u);
    EXPECT_EQ(t.stats().duplicate_messages, 2u);
}

TEST(SequenceTracker, LateOldPacketAfterGapIsADuplicate) {
    itch::SequenceTracker t;
    t.on_packet(1, 5);
    t.on_packet(11, 5);  // gap 6..10, then we move on
    // The "lost" packet shows up late (reordering). We already gave up on it.
    const auto d = t.on_packet(6, 5);
    EXPECT_EQ(d.deliver, 0u);
    EXPECT_EQ(t.stats().gaps, 1u);
}

TEST(SequenceTracker, HeartbeatRevealsGap) {
    itch::SequenceTracker t;
    t.on_packet(1, 5);
    const auto d = t.on_packet(9, 0);  // heartbeat says next is 9: 6..8 lost
    EXPECT_TRUE(d.gap);
    EXPECT_EQ(d.gap_first, 6u);
    EXPECT_EQ(d.gap_last, 8u);
    EXPECT_EQ(t.expected(), 9u);
    EXPECT_EQ(t.stats().duplicate_packets, 0u);  // heartbeats are not duplicates
}

// ---- process_packet ----------------------------------------------------------

TEST(ProcessPacket, DeliversMessagesInOrder) {
    itch::SequenceTracker t;
    DeleteRecorder h;
    itch::ParseStats stats;
    const auto p = packet(1, 3);
    const auto r = itch::process_packet(p.data(), p.size(), t, h, stats);
    EXPECT_EQ(r.status, itch::PacketStatus::Ok);
    EXPECT_EQ(h.refs, (std::vector<std::uint64_t>{1, 2, 3}));
    EXPECT_EQ(stats.by_type['D'], 3u);
}

TEST(ProcessPacket, PartialOverlapSkipsAlreadySeenMessages) {
    itch::SequenceTracker t;
    DeleteRecorder h;
    itch::ParseStats stats;
    const auto a = packet(1, 3);  // 1..3
    const auto b = packet(2, 4);  // 2..5: only 4, 5 are new
    itch::process_packet(a.data(), a.size(), t, h, stats);
    itch::process_packet(b.data(), b.size(), t, h, stats);
    EXPECT_EQ(h.refs, (std::vector<std::uint64_t>{1, 2, 3, 4, 5}));
}

TEST(ProcessPacket, GapIsReportedAndLaterMessagesStillDelivered) {
    itch::SequenceTracker t;
    DeleteRecorder h;
    itch::ParseStats stats;
    const auto a = packet(1, 2);
    const auto c = packet(6, 2);  // 3..5 lost
    itch::process_packet(a.data(), a.size(), t, h, stats);
    const auto r = itch::process_packet(c.data(), c.size(), t, h, stats);
    EXPECT_TRUE(r.decision.gap);
    EXPECT_EQ(r.decision.gap_first, 3u);
    EXPECT_EQ(r.decision.gap_last, 5u);
    EXPECT_EQ(h.refs, (std::vector<std::uint64_t>{1, 2, 6, 7}));
}

TEST(ProcessPacket, MalformedPacketChangesNothing) {
    itch::SequenceTracker t;
    DeleteRecorder h;
    itch::ParseStats stats;
    auto p = packet(1, 3);
    p.resize(p.size() - 5);  // last block cut short
    const auto r = itch::process_packet(p.data(), p.size(), t, h, stats);
    EXPECT_EQ(r.status, itch::PacketStatus::Malformed);
    EXPECT_TRUE(h.refs.empty());  // not even the two complete messages
    EXPECT_EQ(t.expected(), 1u);  // sequence state untouched

    auto q = packet(1, 1);
    q[19] = 5;  // header claims 5 messages, packet holds 1
    EXPECT_EQ(itch::process_packet(q.data(), q.size(), t, h, stats).status,
              itch::PacketStatus::Malformed);
}

TEST(ProcessPacket, EndOfSessionDetectsLostTail) {
    itch::SequenceTracker t;
    DeleteRecorder h;
    itch::ParseStats stats;
    const auto a = packet(1, 2);
    itch::process_packet(a.data(), a.size(), t, h, stats);

    itch::MoldPacketBuilder b(kSession, 10);  // messages 3..9 never sent to us
    const std::size_t size = b.end_of_session();
    const auto r = itch::process_packet(b.data(), size, t, h, stats);
    EXPECT_EQ(r.status, itch::PacketStatus::EndOfSession);
    EXPECT_TRUE(r.decision.gap);
    EXPECT_EQ(t.stats().missing_messages, 7u);
}
