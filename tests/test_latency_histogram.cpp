#include "itch/latency_histogram.h"

#include <gtest/gtest.h>

using H = itch::LatencyHistogram;

TEST(LatencyHistogram, BucketEdges) {
    EXPECT_EQ(H::bucket_of(0), 0u);
    EXPECT_EQ(H::bucket_of(999), 999u);
    EXPECT_EQ(H::bucket_of(1000), 1000u);  // first 10 ns bucket: 1000..1009
    EXPECT_EQ(H::bucket_of(1009), 1000u);
    EXPECT_EQ(H::bucket_of(1010), 1001u);
    EXPECT_EQ(H::bucket_of(9999), 1899u);   // last 10 ns bucket
    EXPECT_EQ(H::bucket_of(10'000), 1900u);  // first 100 ns bucket
    EXPECT_EQ(H::bucket_of(9'999'999), H::kBuckets - 2);
    EXPECT_EQ(H::bucket_of(10'000'000), H::kBuckets - 1);  // overflow
    EXPECT_EQ(H::bucket_of(~0ull), H::kBuckets - 1);
}

TEST(LatencyHistogram, EdgesRoundTrip) {
    // Every bucket's lower and upper edge must map back to that bucket, and
    // consecutive buckets must tile the number line without gaps.
    for (std::size_t i = 0; i + 1 < H::kBuckets; ++i) {
        ASSERT_EQ(H::bucket_of(H::lower_edge(i)), i);
        ASSERT_EQ(H::bucket_of(H::upper_edge(i)), i);
        ASSERT_EQ(H::upper_edge(i) + 1, H::lower_edge(i + 1));
    }
}

TEST(LatencyHistogram, ExactPercentilesBelowOneMicrosecond) {
    H h;
    for (std::uint64_t v = 1; v <= 100; ++v) h.record(v);  // 1..100 ns
    EXPECT_EQ(h.total(), 100u);
    EXPECT_EQ(h.percentile(50), 50u);
    EXPECT_EQ(h.percentile(90), 90u);
    EXPECT_EQ(h.percentile(99), 99u);
    EXPECT_EQ(h.percentile(99.9), 100u);  // rank ceil(99.9) = 100
    EXPECT_EQ(h.percentile(100), 100u);
    EXPECT_EQ(h.max(), 100u);
}

TEST(LatencyHistogram, CoarseBucketsReportUpperEdgeCappedAtMax) {
    H h;
    h.record(1234);  // bucket 1230..1239
    EXPECT_EQ(h.percentile(50), 1234u);  // upper edge 1239, capped by max 1234
    h.record(5000);
    EXPECT_EQ(h.percentile(50), 1239u);  // never understated
}

TEST(LatencyHistogram, TailIsVisible) {
    H h;
    for (int i = 0; i < 999; ++i) h.record(50);
    h.record(20'000'000);  // one 20 ms outlier lands in the overflow bucket
    EXPECT_EQ(h.percentile(99.9), 50u);
    EXPECT_EQ(h.percentile(100), 20'000'000u);  // overflow reports the true max
}

TEST(LatencyHistogram, MergeAddsCountsAndKeepsMax) {
    H a;
    H b;
    a.record(10);
    b.record(20);
    b.record(30);
    a.merge(b);
    EXPECT_EQ(a.total(), 3u);
    EXPECT_EQ(a.max(), 30u);
    EXPECT_EQ(a.percentile(50), 20u);
}

TEST(LatencyHistogram, EmptyHistogramIsZero) {
    H h;
    EXPECT_EQ(h.percentile(99), 0u);
}
