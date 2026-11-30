// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Fixed-size timing statistics for code that must not allocate: a count, a sum,
// a maximum and a histogram with one bucket per power of two. record() is O(1)
// and touches nothing but this object, so it can be called from the loop being
// measured without disturbing it much.
//
// Percentiles come from the histogram, so they are upper bounds: the value
// reported for a percentile is the top of the power-of-two bucket that holds
// it (capped at the true maximum), accurate to a factor of two. That is plenty
// to tell a 100 ns operation from a 10 us one, which is what this is for.

#ifndef WEBHMI_RT_SIM_LATENCY_STATS_H
#define WEBHMI_RT_SIM_LATENCY_STATS_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace webhmi {
namespace rt_sim {

class LatencyStats {
public:
    // Bucket b holds values whose bit length is b: 0, then [1], [2,3], [4,7], ...
    // The last bucket also takes everything larger (>= 2^46 ns, about 19 hours).
    static constexpr std::size_t kBuckets = 48;

    void record(std::uint64_t ns) noexcept {
        ++count_;
        sum_ += ns;
        max_ = std::max(max_, ns);
        ++buckets_[bucket_of(ns)];
    }

    std::uint64_t count() const noexcept { return count_; }
    std::uint64_t max() const noexcept { return max_; }
    std::uint64_t mean() const noexcept { return count_ == 0 ? 0 : sum_ / count_; }

    // The value below which a fraction `q` (0..1) of the recorded values fall,
    // as an upper bound. 0 if nothing was recorded.
    std::uint64_t percentile(double q) const noexcept {
        if (count_ == 0) {
            return 0;
        }
        const double clamped = std::min(1.0, std::max(0.0, q));
        auto rank            = static_cast<std::uint64_t>(clamped * static_cast<double>(count_));
        if (static_cast<double>(rank) < clamped * static_cast<double>(count_)) {
            ++rank;  // round up: the smallest rank that covers the fraction
        }
        rank = std::max<std::uint64_t>(rank, 1);

        std::uint64_t seen = 0;
        for (std::size_t b = 0; b < kBuckets; ++b) {
            seen += buckets_[b];
            if (seen >= rank) {
                return std::min(upper_bound_of(b), max_);
            }
        }
        return max_;
    }

    // How many values fell in bucket `b`; for tests and for printing.
    std::uint64_t bucket(std::size_t b) const noexcept { return b < kBuckets ? buckets_[b] : 0; }

private:
    static std::size_t bucket_of(std::uint64_t ns) noexcept {
        std::size_t bits = 0;
        while (ns != 0 && bits < kBuckets - 1) {
            ns >>= 1U;
            ++bits;
        }
        return bits;
    }

    static std::uint64_t upper_bound_of(std::size_t bucket) noexcept {
        if (bucket == 0) {
            return 0;
        }
        if (bucket >= kBuckets - 1) {
            return UINT64_MAX;
        }
        return (std::uint64_t{1} << bucket) - 1U;
    }

    std::uint64_t count_                         = 0;
    std::uint64_t sum_                           = 0;
    std::uint64_t max_                           = 0;
    std::array<std::uint64_t, kBuckets> buckets_ = {};
};

}  // namespace rt_sim
}  // namespace webhmi

#endif  // WEBHMI_RT_SIM_LATENCY_STATS_H
