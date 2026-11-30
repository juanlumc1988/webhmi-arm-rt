// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "rt_sim/latency_stats.h"

#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

using webhmi::rt_sim::LatencyStats;

TEST(LatencyStats, EmptyReportsZeroes) {
    const LatencyStats s;
    EXPECT_EQ(s.count(), 0U);
    EXPECT_EQ(s.max(), 0U);
    EXPECT_EQ(s.mean(), 0U);
    EXPECT_EQ(s.percentile(0.5), 0U);
    EXPECT_EQ(s.percentile(1.0), 0U);
}

TEST(LatencyStats, OneValueIsEveryPercentile) {
    LatencyStats s;
    s.record(1000);
    EXPECT_EQ(s.count(), 1U);
    EXPECT_EQ(s.mean(), 1000U);
    EXPECT_EQ(s.max(), 1000U);
    for (const double q : {0.0, 0.5, 0.99, 1.0}) {
        EXPECT_EQ(s.percentile(q), 1000U) << "the bucket bound is capped at the true maximum";
    }
}

TEST(LatencyStats, ValuesLandInThePowerOfTwoBucketOfTheirBitLength) {
    struct Case {
        std::uint64_t value;
        std::size_t bucket;
    };
    const Case cases[] = {{0, 0},
                          {1, 1},
                          {2, 2},
                          {3, 2},
                          {4, 3},
                          {7, 3},
                          {8, 4},
                          {255, 8},
                          {256, 9},
                          {(std::uint64_t{1} << 46) - 1, 46},
                          {std::uint64_t{1} << 46, 47},  // the last bucket is "this and larger"
                          {UINT64_MAX, 47}};
    for (const Case& c : cases) {
        LatencyStats s;
        s.record(c.value);
        EXPECT_EQ(s.bucket(c.bucket), 1U) << "value " << c.value;
    }
    const LatencyStats s;
    EXPECT_EQ(s.bucket(LatencyStats::kBuckets), 0U) << "out of range reads as empty";
}

TEST(LatencyStats, MeanAndMaxAreExact) {
    LatencyStats s;
    for (std::uint64_t v = 1; v <= 1000; ++v) {
        s.record(v);
    }
    EXPECT_EQ(s.count(), 1000U);
    EXPECT_EQ(s.max(), 1000U);
    EXPECT_EQ(s.mean(), 500U);  // 500500 / 1000, truncated
}

TEST(LatencyStats, PercentilesAreUpperBoundsWithinAFactorOfTwo) {
    LatencyStats s;
    for (std::uint64_t v = 1; v <= 1000; ++v) {
        s.record(v);
    }
    const struct {
        double q;
        std::uint64_t exact;
    } checks[] = {{0.50, 500}, {0.90, 900}, {0.99, 990}, {0.999, 999}};
    for (const auto& c : checks) {
        const std::uint64_t p = s.percentile(c.q);
        EXPECT_GE(p, c.exact) << "q=" << c.q << ": never below the true value";
        EXPECT_LT(p, 2 * c.exact) << "q=" << c.q << ": less than twice the true value";
    }
    EXPECT_EQ(s.percentile(1.0), 1000U) << "the top is the true maximum";
}

TEST(LatencyStats, PercentilesNeverDecreaseAndOutOfRangeFractionsClamp) {
    LatencyStats s;
    for (std::uint64_t v = 1; v <= 500; ++v) {
        s.record(v * v % 9973);
    }
    std::uint64_t previous = 0;
    for (int i = 0; i <= 100; ++i) {
        const std::uint64_t p = s.percentile(i / 100.0);
        EXPECT_GE(p, previous) << "at " << i << "%";
        previous = p;
    }
    EXPECT_EQ(s.percentile(-3.0), s.percentile(0.0));
    EXPECT_EQ(s.percentile(7.0), s.max());
}

TEST(LatencyStats, TheTailIsNotHiddenByManySmallValues) {
    LatencyStats s;
    for (int i = 0; i < 9990; ++i) {
        s.record(100);
    }
    for (int i = 0; i < 10; ++i) {
        s.record(50000);
    }
    EXPECT_LE(s.percentile(0.99), 127U) << "99% of the values are 100";
    EXPECT_GE(s.percentile(0.9999), 50000U / 2) << "but the slow ones are in the top fraction";
    EXPECT_EQ(s.max(), 50000U);
}
