// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The telemetry as the clients get it (docs/adr/0007, docs/api/telemetry-websocket.md): one JSON
// text message per tick of the pump, the same for every client, built once.
//
//   {"v":1,"type":"telemetry","seq":12,"ts_ns":98765,"rt_dropped":0,"coalesced":3,
//    "signals":[{"id":1,"value":-5,"seq":40,"ts_ns":98700,"flags":0}, ...]}
//
// Everything in it is a number, so there is nothing to escape, and the order of the keys and of the
// signals (by id) is fixed, so that the same input is the same bytes.

#ifndef WEBHMI_TELEMETRY_FRAME_H
#define WEBHMI_TELEMETRY_FRAME_H

#include <cstdint>
#include <string>
#include <vector>

namespace webhmi {
namespace telemetry {

// The version of the messages. A field added to a message is compatible and keeps it; changing the
// meaning of one, or removing it, is a new version (docs/api/telemetry-websocket.md).
constexpr int kProtocolVersion = 1;

// The latest value of one signal in the tick, as the RT side produced it.
struct SignalSample {
    std::uint16_t id    = 0;
    std::int64_t value  = 0;  // raw: the scaling is defined per signal
    std::uint32_t seq   = 0;  // the RT side's count of events produced, dropped ones included
    std::uint64_t ts_ns = 0;  // the RT side's clock when the event was taken
    std::uint16_t flags = 0;
};

// One `telemetry` message. `seq` counts the messages built, so that a client sees how many it
// missed; `rt_dropped` is the ring's counter of events the RT side could not queue (it wraps at
// 2^32); `coalesced` is how many events this message stands for beyond one per signal. `signals`
// are in the order given, which the caller makes ascending by id; `ts_ns` of the message is the
// largest of theirs.
std::string build_telemetry_frame(std::uint64_t seq, std::uint32_t rt_dropped,
                                  std::uint32_t coalesced,
                                  const std::vector<SignalSample>& signals);

}  // namespace telemetry
}  // namespace webhmi

#endif  // WEBHMI_TELEMETRY_FRAME_H
