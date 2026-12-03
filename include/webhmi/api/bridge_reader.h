// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What the web side's API needs to know about the real-time side, as one value
// and one interface. The handlers of the API use IBridgeReader and nothing else
// of the bridge, so they are tested against a fake with no shared memory, and
// the way the real reader finds, loses and finds again the RT process stays in
// one place.

#ifndef WEBHMI_API_BRIDGE_READER_H
#define WEBHMI_API_BRIDGE_READER_H

#include <cstddef>
#include <cstdint>

#include "webhmi/bridge/command_channel.h"
#include "webhmi/bridge/contract.h"

namespace webhmi {
namespace api {

// The telemetry ring as the web side sees it. The counters are the producer's
// and are read only.
struct TelemetryInfo {
    std::uint32_t queued     = 0;  // events waiting to be consumed
    std::uint32_t dropped    = 0;  // events the RT side could not queue; wraps at 2^32
    std::uint32_t high_water = 0;  // the most it has held at once
    std::uint32_t capacity   = 0;
};

struct BridgeSnapshot {
    // The shared region is attached. False if the RT side has never been seen,
    // or its region cannot be found.
    bool connected = false;

    // The RT side has published a status, and it could be read. False in the
    // time between the region being created and the first publish, and if the
    // status could not be read consistently within the reader's bounded retries.
    bool has_status = false;

    bridge::Status status = {};

    TelemetryInfo telemetry = {};  // valid if connected

    // When this was read, on the bridge's clock: what status.timestamp_ns is to
    // be compared with.
    std::uint64_t read_at_ns = 0;
};

class IBridgeReader {
public:
    IBridgeReader()                                = default;
    IBridgeReader(const IBridgeReader&)            = delete;
    IBridgeReader& operator=(const IBridgeReader&) = delete;
    virtual ~IBridgeReader()                       = default;

    // The latest the RT side has published. Never blocks on the RT side, and may
    // be called from several threads at once.
    virtual BridgeSnapshot read() = 0;

    // Takes up to `max` events off the telemetry ring, oldest first, into `out`, and returns how
    // many (0 if the RT side is not there or nothing is queued). The web side is the ring's only
    // consumer, and so there is to be one caller of this in the process: the telemetry pump. Never
    // blocks on the RT side, and does nothing to look for it again (read() does).
    virtual std::size_t drain_telemetry(bridge::TelemetryEvent* out, std::size_t max) = 0;
};

// What came of an attempt to send a command to the RT side.
enum class CommandOutcome {
    kQueued,
    kInvalid,        // validate_command() refused it; nothing was queued
    kQueueFull,      // the RT side is not taking commands as fast as they come; nothing was queued
    kRtUnavailable,  // there is no region to queue into; nothing was queued
};

struct CommandReceipt {
    CommandOutcome outcome = CommandOutcome::kRtUnavailable;
    std::uint32_t id       = 0;  // the id the command was given; 0 if there was no attempt
};

// The web side's end of the command ring, next to the reader (docs/adr/0008, section 8). The
// handlers use this and nothing else of the ring, so that they are tested against a fake.
class IBridgeCommander {
public:
    IBridgeCommander()                                   = default;
    IBridgeCommander(const IBridgeCommander&)            = delete;
    IBridgeCommander& operator=(const IBridgeCommander&) = delete;
    virtual ~IBridgeCommander()                          = default;

    // Queues a command. Called from several threads at once: the ring has one producer, and
    // the implementation sees to it that it is used by one at a time. Never blocks on the RT
    // side, which never waits for the web side.
    virtual CommandReceipt send(bridge::CommandType type, std::int64_t argument) = 0;
};

}  // namespace api
}  // namespace webhmi

#endif  // WEBHMI_API_BRIDGE_READER_H
