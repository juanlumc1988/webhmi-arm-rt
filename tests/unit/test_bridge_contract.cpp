// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/bridge/contract.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <utility>

#include <gtest/gtest.h>

using namespace webhmi::bridge;  // NOLINT(google-build-using-namespace)

// The layout itself is pinned by static_asserts in the header, so a platform
// that lays a type out differently does not build at all. These tests cover the
// computed layout and the validation of what an attaching process finds.

namespace {

// 24-byte slots: ring_bytes = 128 + 24 * 1024 and 128 + 24 * 64; seqlock = 64 + 64;
// mailbox = 192 + 3 * 64.
constexpr std::size_t kDefaultTotal = 128 + 24704 + 1664 + 128 + 384;

void fill_valid(RegionHeader& h, std::size_t& total) {
    ASSERT_EQ(compute_layout(LayoutParams(), &h, &total), LayoutStatus::kOk);
    h.magic.store(kMagic, std::memory_order_release);
}

}  // namespace

TEST(BridgeContractLayout, DefaultLayoutIsPinned) {
    RegionHeader h;
    std::size_t total = 0;
    ASSERT_EQ(compute_layout(LayoutParams(), &h, &total), LayoutStatus::kOk);

    EXPECT_EQ(total, kDefaultTotal);
    EXPECT_EQ(total, 27008U);
    EXPECT_EQ(h.magic.load(), 0U) << "the creator publishes the magic last";
    EXPECT_EQ(h.version_major, kVersionMajor);
    EXPECT_EQ(h.version_minor, kVersionMinor);
    EXPECT_EQ(h.header_bytes, 128U);
    EXPECT_EQ(h.region_bytes, 27008U);

    const std::uint32_t offsets[] = {128, 24832, 26496, 26624};
    const std::uint32_t bytes[]   = {24704, 1664, 128, 384};
    const std::uint32_t sizes[]   = {24, 24, 40, 32};
    const std::uint32_t counts[]  = {1024, 64, 1, 3};
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        EXPECT_EQ(h.channels[i].offset, offsets[i]) << "channel " << i;
        EXPECT_EQ(h.channels[i].bytes, bytes[i]) << "channel " << i;
        EXPECT_EQ(h.channels[i].slot_size, sizes[i]) << "channel " << i;
        EXPECT_EQ(h.channels[i].slot_count, counts[i]) << "channel " << i;
    }
    for (const std::uint32_t word : h.reserved) {
        EXPECT_EQ(word, 0U);
    }
}

TEST(BridgeContractLayout, ChannelsAreAlignedOrderedAndTileTheRegion) {
    const std::uint32_t slots[] = {2, 4, 64, 1024, 4096, kMaxRingSlots};
    for (const std::uint32_t telemetry : slots) {
        for (const std::uint32_t commands : slots) {
            LayoutParams p;
            p.telemetry_slots = telemetry;
            p.command_slots   = commands;
            RegionHeader h;
            std::size_t total = 0;
            ASSERT_EQ(compute_layout(p, &h, &total), LayoutStatus::kOk);

            std::uint64_t expected_offset = h.header_bytes;
            for (const ChannelDesc& c : h.channels) {
                EXPECT_EQ(c.offset % kCacheLine, 0U);
                EXPECT_EQ(c.offset, expected_offset) << "channels must be packed in order";
                expected_offset += c.bytes;
            }
            EXPECT_EQ(expected_offset, total);
            EXPECT_EQ(h.region_bytes, total);

            // What compute_layout produces is, by definition, valid.
            h.magic.store(kMagic, std::memory_order_release);
            EXPECT_EQ(validate_header(h, total), HeaderStatus::kOk);
        }
    }
}

TEST(BridgeContractLayout, RejectsBadParameters) {
    RegionHeader h;
    std::size_t total = 0;

    const std::uint32_t bad[] = {0,          1, 3, 6, 1000, kMaxRingSlots + 1, kMaxRingSlots * 2,
                                 0xFFFFFFFFU};
    for (const std::uint32_t slots : bad) {
        LayoutParams p;
        p.telemetry_slots = slots;
        EXPECT_EQ(compute_layout(p, &h, &total), LayoutStatus::kBadParams) << "telemetry " << slots;
        p               = LayoutParams();
        p.command_slots = slots;
        EXPECT_EQ(compute_layout(p, &h, &total), LayoutStatus::kBadParams) << "commands " << slots;
    }
    EXPECT_EQ(compute_layout(LayoutParams(), nullptr, &total), LayoutStatus::kBadParams);
    EXPECT_EQ(compute_layout(LayoutParams(), &h, nullptr), LayoutStatus::kBadParams);
}

TEST(BridgeContractValidate, AcceptsAFreshLayout) {
    RegionHeader h;
    std::size_t total = 0;
    fill_valid(h, total);
    EXPECT_EQ(validate_header(h, total), HeaderStatus::kOk);
}

TEST(BridgeContractValidate, AcceptsALargerMappingThanTheRegion) {
    // A file can be rounded up to a page; what counts is what the header says.
    RegionHeader h;
    std::size_t total = 0;
    fill_valid(h, total);
    EXPECT_EQ(validate_header(h, total + 4096), HeaderStatus::kOk);
}

TEST(BridgeContractValidate, RegionNotYetPublishedIsNotReady) {
    // compute_layout leaves the magic at zero, which is what an attacher sees
    // while the creator is still initialising.
    RegionHeader h;
    std::size_t total = 0;
    ASSERT_EQ(compute_layout(LayoutParams(), &h, &total), LayoutStatus::kOk);
    EXPECT_EQ(validate_header(h, total), HeaderStatus::kNotPublished);
}

// "Not published" and "not ours" are told apart by the one read of the magic, so that no
// timing of a creator can turn the first into the second: a zero is the first whatever else
// is in the header (a region that was just sized is all zeros), and any other magic is the
// second, whatever else is in it.
TEST(BridgeContractValidate, TheMagicAloneSaysNotPublishedOrNotOurs) {
    RegionHeader h{};  // zeros, as an object that has just been sized reads
    EXPECT_EQ(validate_header(h, sizeof(h)), HeaderStatus::kNotPublished) << "all zeros";

    std::size_t total = 0;
    ASSERT_EQ(compute_layout(LayoutParams(), &h, &total), LayoutStatus::kOk);
    h.header_bytes = 7;  // wrong, and no matter: it was not published
    EXPECT_EQ(validate_header(h, total), HeaderStatus::kNotPublished);

    for (const std::uint32_t magic : {1U, kMagic ^ 1U, 0xFFFFFFFFU, kMagic << 1}) {
        h.magic.store(magic);
        EXPECT_EQ(validate_header(h, total), HeaderStatus::kBadMagic) << magic;
    }
    h.magic.store(kMagic);
    EXPECT_NE(validate_header(h, total), HeaderStatus::kNotPublished);
    EXPECT_NE(validate_header(h, total), HeaderStatus::kBadMagic);
}

TEST(BridgeContractValidate, AcceptsANewerMinorVersionAndUsedReservedWords) {
    RegionHeader h;
    std::size_t total = 0;
    fill_valid(h, total);
    h.version_minor = static_cast<std::uint16_t>(kVersionMinor + 7);
    h.reserved[0]   = 0xDEADBEEFU;
    h.reserved[11]  = 1;
    EXPECT_EQ(validate_header(h, total), HeaderStatus::kOk);
}

TEST(BridgeContractValidate, RejectsAMappingSmallerThanAHeader) {
    RegionHeader h;
    std::size_t total = 0;
    fill_valid(h, total);
    EXPECT_EQ(validate_header(h, 0), HeaderStatus::kTooSmall);
    EXPECT_EQ(validate_header(h, sizeof(RegionHeader) - 1), HeaderStatus::kTooSmall);
}

namespace {

struct Mutation {
    const char* name;
    std::function<void(RegionHeader&)> apply;
    HeaderStatus expected;
    std::size_t shrink_mapping_by;
};

}  // namespace

// Each case breaks exactly one thing in an otherwise valid header, so that every
// check in validate_header is shown to be reachable and to be what rejects it.
TEST(BridgeContractValidate, RejectsEachInconsistencyForTheRightReason) {
    const Mutation cases[] = {
        {"magic", [](RegionHeader& h) { h.magic.store(kMagic ^ 1U); }, HeaderStatus::kBadMagic, 0},
        {"zero magic", [](RegionHeader& h) { h.magic.store(0); }, HeaderStatus::kNotPublished, 0},
        {"older major",
         [](RegionHeader& h) { h.version_major = static_cast<std::uint16_t>(kVersionMajor - 1); },
         HeaderStatus::kIncompatibleVersion, 0},
        {"newer major",
         [](RegionHeader& h) { h.version_major = static_cast<std::uint16_t>(kVersionMajor + 1); },
         HeaderStatus::kIncompatibleVersion, 0},
        {"header_bytes", [](RegionHeader& h) { h.header_bytes += 64; }, HeaderStatus::kBadHeader,
         0},
        {"region_bytes below the header", [](RegionHeader& h) { h.region_bytes = 64; },
         HeaderStatus::kBadHeader, 0},
        {"region_bytes beyond the mapping", [](RegionHeader& h) { h.region_bytes += 64; },
         HeaderStatus::kBadHeader, 0},
        {"mapping truncated", [](RegionHeader&) {}, HeaderStatus::kBadHeader, 64},
        {"telemetry slot_size", [](RegionHeader& h) { h.channels[0].slot_size += 8; },
         HeaderStatus::kBadChannel, 0},
        {"status slot_size", [](RegionHeader& h) { h.channels[2].slot_size = 36; },
         HeaderStatus::kBadChannel, 0},
        {"ring slots not a power of two", [](RegionHeader& h) { h.channels[1].slot_count = 100; },
         HeaderStatus::kBadChannel, 0},
        {"ring slots zero", [](RegionHeader& h) { h.channels[0].slot_count = 0; },
         HeaderStatus::kBadChannel, 0},
        {"seqlock slots", [](RegionHeader& h) { h.channels[2].slot_count = 2; },
         HeaderStatus::kBadChannel, 0},
        {"mailbox buffers", [](RegionHeader& h) { h.channels[3].slot_count = 2; },
         HeaderStatus::kBadChannel, 0},
        {"bytes disagree with slots", [](RegionHeader& h) { h.channels[0].bytes -= 64; },
         HeaderStatus::kBadChannel, 0},
        {"offset not cache aligned", [](RegionHeader& h) { h.channels[1].offset += 4; },
         HeaderStatus::kBadChannel, 0},
        {"channel overlaps the header", [](RegionHeader& h) { h.channels[0].offset = 64; },
         HeaderStatus::kBadChannel, 0},
        {"channels overlap", [](RegionHeader& h) { h.channels[1].offset = h.channels[0].offset; },
         HeaderStatus::kBadChannel, 0},
        {"channels out of order",
         [](RegionHeader& h) { std::swap(h.channels[2].offset, h.channels[3].offset); },
         HeaderStatus::kBadChannel, 0},
        {"channel past the region", [](RegionHeader& h) { h.channels[3].offset += 4096; },
         HeaderStatus::kBadChannel, 0},
    };

    for (const Mutation& m : cases) {
        RegionHeader h;
        std::size_t total = 0;
        fill_valid(h, total);
        ASSERT_EQ(validate_header(h, total), HeaderStatus::kOk) << m.name;
        m.apply(h);
        EXPECT_EQ(validate_header(h, total - m.shrink_mapping_by), m.expected) << m.name;
    }
}

TEST(BridgeContractValidate, EveryStatusHasADistinctDescription) {
    const HeaderStatus all[] = {HeaderStatus::kOk,
                                HeaderStatus::kTooSmall,
                                HeaderStatus::kNotPublished,
                                HeaderStatus::kBadMagic,
                                HeaderStatus::kIncompatibleVersion,
                                HeaderStatus::kBadHeader,
                                HeaderStatus::kBadChannel};
    std::set<std::string> seen;
    for (const HeaderStatus s : all) {
        const std::string text = to_string(s);
        EXPECT_FALSE(text.empty());
        EXPECT_NE(text, "unknown");
        seen.insert(text);
    }
    EXPECT_EQ(seen.size(), sizeof(all) / sizeof(all[0]));
}
