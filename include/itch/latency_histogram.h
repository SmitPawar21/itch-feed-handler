#pragma once
// Fixed-bucket latency histogram: record() is an array increment, so it can sit
// inside a measurement loop without allocating or distorting the measurement.
//
// Bucket layout ("log-linear"): exact (1 ns wide) below 1 us, then each decade
// is split into 900 equal buckets:
//      0 ..     999 ns   width    1 ns   (1000 buckets)
//   1000 ..   9 999 ns   width   10 ns   ( 900 buckets)
//  10 us ..  99.99 us    width  100 ns   ( 900 buckets)
//  100 us ..  999.9 us   width    1 us   ( 900 buckets)
//    1 ms ..   9.99 ms   width   10 us   ( 900 buckets)
//   >= 10 ms             one overflow bucket
// So every recorded value is known to within 1% (3 significant digits), with a
// fixed 4601 counters (~37 KB). The exact maximum is tracked separately.

#include <array>
#include <cstddef>
#include <cstdint>

namespace itch {

class LatencyHistogram {
public:
    static constexpr std::size_t kExact = 1000;      // 1 ns buckets below this
    static constexpr std::size_t kPerDecade = 900;   // buckets per later decade
    static constexpr int kDecades = 4;               // 1us-10us ... 1ms-10ms
    static constexpr std::size_t kBuckets = kExact + kPerDecade * kDecades + 1;  // +overflow

    void record(std::uint64_t ns) noexcept {
        ++counts_[bucket_of(ns)];
        ++total_;
        if (ns > max_) max_ = ns;
    }

    void merge(const LatencyHistogram& other) noexcept {
        for (std::size_t i = 0; i < kBuckets; ++i) counts_[i] += other.counts_[i];
        total_ += other.total_;
        if (other.max_ > max_) max_ = other.max_;
    }

    // Value at percentile p (0 < p <= 100): the UPPER edge of the bucket holding
    // the sample of rank ceil(p% * total), capped at the true max. Reporting the
    // upper edge means we never understate latency.
    std::uint64_t percentile(double p) const noexcept {
        if (total_ == 0) return 0;
        // Multiply before dividing: p * total is exact for integer-valued products,
        // while p / 100 (e.g. 0.9) is not representable in binary floating point.
        const double exact_rank = p * static_cast<double>(total_) / 100.0;
        std::uint64_t rank = static_cast<std::uint64_t>(exact_rank);
        if (static_cast<double>(rank) < exact_rank) ++rank;  // ceil
        if (rank == 0) rank = 1;
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < kBuckets; ++i) {
            seen += counts_[i];
            if (seen >= rank) {
                const std::uint64_t upper = upper_edge(i);
                return upper < max_ ? upper : max_;
            }
        }
        return max_;
    }

    static std::size_t bucket_of(std::uint64_t ns) noexcept {
        if (ns < kExact) return static_cast<std::size_t>(ns);
        std::uint64_t base = kExact;  // start of the current decade
        std::uint64_t width = 1;
        std::size_t index = kExact;
        for (int d = 0; d < kDecades; ++d) {
            width *= 10;
            if (ns < base * 10) return index + static_cast<std::size_t>((ns - base) / width);
            index += kPerDecade;
            base *= 10;
        }
        return kBuckets - 1;  // overflow
    }

    // Smallest value that lands in bucket i.
    static std::uint64_t lower_edge(std::size_t i) noexcept {
        if (i < kExact) return i;
        std::uint64_t base = kExact;
        std::uint64_t width = 10;
        i -= kExact;
        while (i >= kPerDecade) {
            i -= kPerDecade;
            base *= 10;
            width *= 10;
        }
        return base + i * width;
    }

    // Largest value that lands in bucket i (overflow bucket: unbounded).
    static std::uint64_t upper_edge(std::size_t i) noexcept {
        if (i == kBuckets - 1) return ~std::uint64_t{0};
        return lower_edge(i + 1) - 1;
    }

    std::uint64_t count(std::size_t bucket) const { return counts_[bucket]; }
    std::uint64_t total() const { return total_; }
    std::uint64_t max() const { return max_; }

private:
    std::array<std::uint64_t, kBuckets> counts_{};
    std::uint64_t total_ = 0;
    std::uint64_t max_ = 0;
};

}  // namespace itch
