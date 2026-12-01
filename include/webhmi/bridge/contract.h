// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The data contract of the RT <-> web bridge: what the two processes agree on
// byte for byte, in one shared-memory region.
//
// Written in C++11 on purpose (docs/adr/0001): this header is shared with the
// real-time side, which may have to build with the oldest toolchain a BSP
// ships.
//
// Three kinds of type live here, with different guarantees:
//
//   Payloads (TelemetryEvent, Command, Status, Setpoints)
//       Trivially copyable, fixed-width members, no padding surprises: size and
//       offsets are pinned by static_assert, so a compiler or ABI that lays
//       them out differently fails to build instead of corrupting data. These
//       are the reference payloads of the bridge; an application replaces
//       them, and bumps the version, to carry its own signals.
//
//   Control blocks (RingControl, SeqlockControl, MailboxControl)
//       Hold the atomics that synchronise the two sides. Standard layout, with
//       fields owned by different sides on different cache lines so that one
//       side's writes do not bounce the other's line.
//
//   The region header (RegionHeader, ChannelDesc)
//       Magic, version, sizes and where each channel lives. Validated before
//       anything else is touched.
//
// Ownership of each channel, which the rest of the bridge relies on:
//
//   telemetry   RT -> web   SPSC ring, every event, lossy when full
//   commands    web -> RT   SPSC ring, every command, rejected when full
//   status      RT -> web   seqlock, latest value; RT is the only writer
//   setpoints   web -> RT   triple buffer, latest value; RT never waits
//
// All synchronisation uses 32-bit atomics only. 64-bit atomics are not
// lock-free on every 32-bit ARM core, and a lock-based fallback would use a
// process-private mutex, which is meaningless in shared memory.

#ifndef WEBHMI_BRIDGE_CONTRACT_H
#define WEBHMI_BRIDGE_CONTRACT_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace webhmi {
namespace bridge {

// "WHMI" as a 32-bit value. Written last, with release semantics, so a process
// that attaches while the creator is still initialising sees "not ready".
constexpr std::uint32_t kMagic = 0x57484D49U;

// Major changes when a layout changes incompatibly; minor when something is
// added in space that older readers ignore (the reserved words).
constexpr std::uint16_t kVersionMajor = 1;
constexpr std::uint16_t kVersionMinor = 0;

// Large enough for every ARM Linux core this targets (32 or 64 bytes) and for
// x86; being too big only wastes a few bytes.
constexpr std::size_t kCacheLine = 64;

// Only these atomics are used across processes, and they must be lock-free.
// std::atomic<T>::is_always_lock_free is C++17, so state it with the C++11
// macros and tie them to the type actually used.
static_assert(std::is_same<std::uint32_t, unsigned int>::value,
              "the lock-free check below is stated for unsigned int");
static_assert(ATOMIC_INT_LOCK_FREE == 2, "32-bit atomics must be always lock-free");
static_assert(sizeof(std::atomic<std::uint32_t>) == 4, "atomic<uint32_t> must be 4 bytes");

constexpr std::uint64_t round_up(std::uint64_t n, std::uint64_t align) {
    return (n + align - 1U) / align * align;
}

// ---------------------------------------------------------------------------
// Payloads
// ---------------------------------------------------------------------------

// RT -> web, one per event, through the telemetry ring.
struct TelemetryEvent {
    std::uint64_t timestamp_ns;  // CLOCK_MONOTONIC, taken by the RT side
    std::int64_t value;          // raw; the scaling is defined per signal_id
    std::uint32_t sequence;      // counts events produced, including ones the ring dropped
    std::uint16_t signal_id;
    std::uint16_t flags;
};

// web -> RT, one per request, through the command ring. Validated by the web
// side before it is queued and again by the RT side before it is acted on.
struct Command {
    std::uint64_t timestamp_ns;  // when the web side queued it, for the audit trail
    std::int64_t argument;
    std::uint32_t id;        // assigned by the web side, echoed in audit records
    std::uint16_t type;      // see command_channel.h
    std::uint16_t reserved;  // must be zero
};

// RT -> web, the latest value, through the status seqlock.
struct Status {
    std::uint64_t timestamp_ns;
    std::uint64_t cycle_count;
    std::uint64_t worst_lateness_ns;  // worst wake-up lateness the RT loop has seen
    std::uint32_t mode;
    std::uint32_t flags;
    std::uint32_t commands_applied;
    std::uint32_t commands_rejected;  // refused by the RT side's own validation
};

// web -> RT, the latest value, through the setpoint triple buffer.
struct Setpoints {
    std::uint64_t timestamp_ns;
    std::int64_t values[3];
};

static_assert(std::is_trivially_copyable<TelemetryEvent>::value, "payloads are copied bytewise");
static_assert(std::is_trivially_copyable<Command>::value, "payloads are copied bytewise");
static_assert(std::is_trivially_copyable<Status>::value, "payloads are copied bytewise");
static_assert(std::is_trivially_copyable<Setpoints>::value, "payloads are copied bytewise");
static_assert(std::is_standard_layout<TelemetryEvent>::value, "payloads have a defined layout");
static_assert(std::is_standard_layout<Command>::value, "payloads have a defined layout");
static_assert(std::is_standard_layout<Status>::value, "payloads have a defined layout");
static_assert(std::is_standard_layout<Setpoints>::value, "payloads have a defined layout");

static_assert(sizeof(TelemetryEvent) == 24 && alignof(TelemetryEvent) == 8,
              "TelemetryEvent layout");
static_assert(offsetof(TelemetryEvent, timestamp_ns) == 0, "TelemetryEvent layout");
static_assert(offsetof(TelemetryEvent, value) == 8, "TelemetryEvent layout");
static_assert(offsetof(TelemetryEvent, sequence) == 16, "TelemetryEvent layout");
static_assert(offsetof(TelemetryEvent, signal_id) == 20, "TelemetryEvent layout");
static_assert(offsetof(TelemetryEvent, flags) == 22, "TelemetryEvent layout");

static_assert(sizeof(Command) == 24 && alignof(Command) == 8, "Command layout");
static_assert(offsetof(Command, timestamp_ns) == 0, "Command layout");
static_assert(offsetof(Command, argument) == 8, "Command layout");
static_assert(offsetof(Command, id) == 16, "Command layout");
static_assert(offsetof(Command, type) == 20, "Command layout");
static_assert(offsetof(Command, reserved) == 22, "Command layout");

static_assert(sizeof(Status) == 40 && alignof(Status) == 8, "Status layout");
static_assert(offsetof(Status, timestamp_ns) == 0, "Status layout");
static_assert(offsetof(Status, cycle_count) == 8, "Status layout");
static_assert(offsetof(Status, worst_lateness_ns) == 16, "Status layout");
static_assert(offsetof(Status, mode) == 24, "Status layout");
static_assert(offsetof(Status, flags) == 28, "Status layout");
static_assert(offsetof(Status, commands_applied) == 32, "Status layout");
static_assert(offsetof(Status, commands_rejected) == 36, "Status layout");

static_assert(sizeof(Setpoints) == 32 && alignof(Setpoints) == 8, "Setpoints layout");
static_assert(offsetof(Setpoints, timestamp_ns) == 0, "Setpoints layout");
static_assert(offsetof(Setpoints, values) == 8, "Setpoints layout");

// ---------------------------------------------------------------------------
// Control blocks
// ---------------------------------------------------------------------------

// SPSC ring. The producer owns the first line, the consumer the second, and
// each only reads the other's.
struct RingControl {
    alignas(kCacheLine) std::atomic<std::uint32_t> head;  // next slot to write; free-running
    std::atomic<std::uint32_t> dropped;     // pushes refused because full; wraps at 2^32
    std::atomic<std::uint32_t> high_water;  // highest occupancy the producer saw
    alignas(kCacheLine) std::atomic<std::uint32_t> tail;  // next slot to read; free-running
};

// Seqlock: an even sequence means stable, odd means a write is in progress. The
// payload follows as 32-bit atomic words.
struct SeqlockControl {
    alignas(kCacheLine) std::atomic<std::uint32_t> sequence;
};

// Triple buffer. `middle` holds the index of the hand-over buffer in its low
// bits and a "new data" flag above them. `back` is the producer's private
// buffer and `front` the consumer's; both live here, not in the processes, so
// that either side can restart without losing track of its buffer.
struct MailboxControl {
    alignas(kCacheLine) std::atomic<std::uint32_t> middle;
    alignas(kCacheLine) std::uint32_t back;
    alignas(kCacheLine) std::uint32_t front;
};

static_assert(std::is_standard_layout<RingControl>::value, "control blocks have a defined layout");
static_assert(std::is_standard_layout<SeqlockControl>::value,
              "control blocks have a defined layout");
static_assert(std::is_standard_layout<MailboxControl>::value,
              "control blocks have a defined layout");

static_assert(sizeof(RingControl) == 128 && alignof(RingControl) == kCacheLine,
              "RingControl layout");
static_assert(offsetof(RingControl, head) == 0, "RingControl layout");
static_assert(offsetof(RingControl, dropped) == 4, "RingControl layout");
static_assert(offsetof(RingControl, high_water) == 8, "RingControl layout");
static_assert(offsetof(RingControl, tail) == 64, "RingControl layout");

static_assert(sizeof(SeqlockControl) == 64 && alignof(SeqlockControl) == kCacheLine,
              "SeqlockControl layout");
static_assert(offsetof(SeqlockControl, sequence) == 0, "SeqlockControl layout");

static_assert(sizeof(MailboxControl) == 192 && alignof(MailboxControl) == kCacheLine,
              "MailboxControl layout");
static_assert(offsetof(MailboxControl, middle) == 0, "MailboxControl layout");
static_assert(offsetof(MailboxControl, back) == 64, "MailboxControl layout");
static_assert(offsetof(MailboxControl, front) == 128, "MailboxControl layout");

constexpr std::uint32_t kMailboxBuffers = 3;

// Bytes a channel occupies: its control block, then its payload area rounded up
// to a cache line so that neighbouring channels never share one.
constexpr std::uint64_t ring_bytes(std::uint64_t slot_size, std::uint64_t slots) {
    return sizeof(RingControl) + round_up(slot_size * slots, kCacheLine);
}
constexpr std::uint64_t seqlock_bytes(std::uint64_t payload_size) {
    return sizeof(SeqlockControl) + round_up(payload_size, kCacheLine);
}
constexpr std::uint64_t mailbox_bytes(std::uint64_t payload_size) {
    return sizeof(MailboxControl) + kMailboxBuffers * round_up(payload_size, kCacheLine);
}

// ---------------------------------------------------------------------------
// Region header
// ---------------------------------------------------------------------------

enum class Channel : std::uint32_t {
    kTelemetry = 0,  // RT -> web, SPSC ring of TelemetryEvent
    kCommands  = 1,  // web -> RT, SPSC ring of Command
    kStatus    = 2,  // RT -> web, seqlock of Status
    kSetpoints = 3,  // web -> RT, triple buffer of Setpoints
};
constexpr std::size_t kChannelCount = 4;

struct ChannelDesc {
    std::uint32_t offset;      // from the start of the region; a multiple of kCacheLine
    std::uint32_t bytes;       // control block + payload area
    std::uint32_t slot_size;   // sizeof the payload
    std::uint32_t slot_count;  // ring: power of two; seqlock: 1; mailbox: 3
};

struct alignas(kCacheLine) RegionHeader {
    std::atomic<std::uint32_t> magic;  // kMagic once the region is fully initialised
    std::uint16_t version_major;
    std::uint16_t version_minor;
    std::uint32_t header_bytes;  // sizeof(RegionHeader) as the creator built it
    std::uint32_t region_bytes;  // the whole region
    ChannelDesc channels[kChannelCount];
    std::uint32_t reserved[12];  // zero; room for compatible additions
};

static_assert(std::is_standard_layout<RegionHeader>::value, "the header has a defined layout");
static_assert(sizeof(ChannelDesc) == 16 && alignof(ChannelDesc) == 4, "ChannelDesc layout");
static_assert(sizeof(RegionHeader) == 128 && alignof(RegionHeader) == kCacheLine,
              "RegionHeader layout");
static_assert(offsetof(RegionHeader, magic) == 0, "RegionHeader layout");
static_assert(offsetof(RegionHeader, version_major) == 4, "RegionHeader layout");
static_assert(offsetof(RegionHeader, version_minor) == 6, "RegionHeader layout");
static_assert(offsetof(RegionHeader, header_bytes) == 8, "RegionHeader layout");
static_assert(offsetof(RegionHeader, region_bytes) == 12, "RegionHeader layout");
static_assert(offsetof(RegionHeader, channels) == 16, "RegionHeader layout");
static_assert(offsetof(RegionHeader, reserved) == 80, "RegionHeader layout");

// ---------------------------------------------------------------------------
// Layout and validation
// ---------------------------------------------------------------------------

constexpr std::uint32_t kMinRingSlots = 2;
constexpr std::uint32_t kMaxRingSlots = 1U << 20;

// A ring holds a power of two number of slots, so that free-running 32-bit
// counters can be masked into an index and wrap without a special case.
constexpr bool valid_ring_slots(std::uint32_t slots) {
    return slots >= kMinRingSlots && slots <= kMaxRingSlots && (slots & (slots - 1U)) == 0U;
}

constexpr std::uint32_t kDefaultTelemetrySlots = 1024;
constexpr std::uint32_t kDefaultCommandSlots   = 64;

// The header stores offsets and sizes in 32 bits. With the ring limit above, the
// largest possible region is far below that; this keeps it true if either
// changes, instead of a runtime check that could never fire.
static_assert(sizeof(RegionHeader) + ring_bytes(sizeof(TelemetryEvent), kMaxRingSlots) +
                      ring_bytes(sizeof(Command), kMaxRingSlots) + 4096U <
                  0xFFFFFFFFULL,
              "the largest region must fit the 32-bit offsets of the header");

struct LayoutParams {
    std::uint32_t telemetry_slots = kDefaultTelemetrySlots;
    std::uint32_t command_slots   = kDefaultCommandSlots;
};

enum class LayoutStatus {
    kOk,
    kBadParams,  // a null pointer, or a ring size that is not a power of two in range
};

// Fills `header` (everything except magic, which stays zero: the creator
// publishes it last) and the total region size for these parameters.
LayoutStatus compute_layout(const LayoutParams& params, RegionHeader* header,
                            std::size_t* total_bytes);

enum class HeaderStatus {
    kOk,
    kTooSmall,             // fewer bytes than a header
    kNotPublished,         // the magic is still zero: its creator has not finished
    kBadMagic,             // a magic that is not ours: not a bridge region
    kIncompatibleVersion,  // a different major version
    kBadHeader,            // header or region size disagree with what was mapped
    kBadChannel,           // a channel descriptor that is inconsistent with the contract
};

// Checks a header read from `region_bytes` of mapped memory, before any channel
// is touched. Reads `magic` once, with acquire semantics, pairing with the creator's
// release store, and decides from that read alone whether the region is not published
// yet (zero: try again) or not ours (anything else that is not kMagic: never right).
// Two reads, one to judge and one to find out why it failed, would let a creator that
// publishes in between turn a region that was not ready into one that looks not to be
// ours, and which nobody retries.
HeaderStatus validate_header(const RegionHeader& header, std::size_t region_bytes);

const char* to_string(HeaderStatus status);

}  // namespace bridge
}  // namespace webhmi

#endif  // WEBHMI_BRIDGE_CONTRACT_H
