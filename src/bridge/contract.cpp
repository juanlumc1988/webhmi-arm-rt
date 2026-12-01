// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/bridge/contract.h"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace webhmi {
namespace bridge {

namespace {

// What the contract says about each channel, indexed like RegionHeader::channels.
std::uint32_t payload_size(std::size_t channel) {
    switch (channel) {
    case static_cast<std::size_t>(Channel::kTelemetry):
        return sizeof(TelemetryEvent);
    case static_cast<std::size_t>(Channel::kCommands):
        return sizeof(Command);
    case static_cast<std::size_t>(Channel::kStatus):
        return sizeof(Status);
    default:
        return sizeof(Setpoints);
    }
}

bool valid_slot_count(std::size_t channel, std::uint32_t slot_count) {
    switch (channel) {
    case static_cast<std::size_t>(Channel::kTelemetry):
    case static_cast<std::size_t>(Channel::kCommands):
        return valid_ring_slots(slot_count);
    case static_cast<std::size_t>(Channel::kStatus):
        return slot_count == 1;
    default:
        return slot_count == kMailboxBuffers;
    }
}

// Only meaningful when valid_slot_count() holds.
std::uint64_t channel_bytes(std::size_t channel, std::uint32_t slot_count) {
    switch (channel) {
    case static_cast<std::size_t>(Channel::kTelemetry):
    case static_cast<std::size_t>(Channel::kCommands):
        return ring_bytes(payload_size(channel), slot_count);
    case static_cast<std::size_t>(Channel::kStatus):
        return seqlock_bytes(payload_size(channel));
    default:
        return mailbox_bytes(payload_size(channel));
    }
}

}  // namespace

LayoutStatus compute_layout(const LayoutParams& params, RegionHeader* header,
                            std::size_t* total_bytes) {
    if (header == nullptr || total_bytes == nullptr) {
        return LayoutStatus::kBadParams;
    }
    if (!valid_ring_slots(params.telemetry_slots) || !valid_ring_slots(params.command_slots)) {
        return LayoutStatus::kBadParams;
    }

    const std::uint32_t slot_counts[kChannelCount] = {params.telemetry_slots, params.command_slots,
                                                      1U, kMailboxBuffers};

    // Cannot overflow 32 bits: see the static_assert on kMaxRingSlots.
    ChannelDesc descs[kChannelCount];
    std::uint64_t cursor = sizeof(RegionHeader);
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        const std::uint64_t bytes = channel_bytes(i, slot_counts[i]);
        descs[i].offset           = static_cast<std::uint32_t>(cursor);
        descs[i].bytes            = static_cast<std::uint32_t>(bytes);
        descs[i].slot_size        = payload_size(i);
        descs[i].slot_count       = slot_counts[i];
        cursor += bytes;
    }

    header->magic.store(0, std::memory_order_relaxed);
    header->version_major = kVersionMajor;
    header->version_minor = kVersionMinor;
    header->header_bytes  = static_cast<std::uint32_t>(sizeof(RegionHeader));
    header->region_bytes  = static_cast<std::uint32_t>(cursor);
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        header->channels[i] = descs[i];
    }
    for (std::uint32_t& word : header->reserved) {
        word = 0;
    }
    *total_bytes = static_cast<std::size_t>(cursor);
    return LayoutStatus::kOk;
}

HeaderStatus validate_header(const RegionHeader& header, std::size_t region_bytes) {
    if (region_bytes < sizeof(RegionHeader)) {
        return HeaderStatus::kTooSmall;
    }
    // One read, and the whole decision is made from it.
    const std::uint32_t magic = header.magic.load(std::memory_order_acquire);
    if (magic == 0) {
        return HeaderStatus::kNotPublished;
    }
    if (magic != kMagic) {
        return HeaderStatus::kBadMagic;
    }
    if (header.version_major != kVersionMajor) {
        return HeaderStatus::kIncompatibleVersion;
    }
    // A newer minor version only adds things older readers ignore, so any minor
    // is accepted; the sizes below are what must agree.
    if (header.header_bytes != sizeof(RegionHeader) || header.region_bytes < header.header_bytes ||
        header.region_bytes > region_bytes) {
        return HeaderStatus::kBadHeader;
    }

    std::uint64_t previous_end = header.header_bytes;
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        const ChannelDesc& c = header.channels[i];
        if (c.slot_size != payload_size(i) || !valid_slot_count(i, c.slot_count) ||
            c.bytes != channel_bytes(i, c.slot_count)) {
            return HeaderStatus::kBadChannel;
        }
        if (c.offset % kCacheLine != 0 || c.offset < previous_end ||
            static_cast<std::uint64_t>(c.offset) + c.bytes > header.region_bytes) {
            return HeaderStatus::kBadChannel;
        }
        previous_end = static_cast<std::uint64_t>(c.offset) + c.bytes;
    }
    return HeaderStatus::kOk;
}

const char* to_string(HeaderStatus status) {
    switch (status) {
    case HeaderStatus::kOk:
        return "ok";
    case HeaderStatus::kTooSmall:
        return "region smaller than a header";
    case HeaderStatus::kNotPublished:
        return "not published yet (its creator has not finished)";
    case HeaderStatus::kBadMagic:
        return "bad magic (not a bridge region)";
    case HeaderStatus::kIncompatibleVersion:
        return "incompatible major version";
    case HeaderStatus::kBadHeader:
        return "header sizes disagree with the mapped region";
    case HeaderStatus::kBadChannel:
        return "inconsistent channel descriptor";
    }
    return "unknown";
}

}  // namespace bridge
}  // namespace webhmi
