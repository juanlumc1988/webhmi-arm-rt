// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/telemetry/frame.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace webhmi {
namespace telemetry {

std::string build_telemetry_frame(std::uint64_t seq, std::uint32_t rt_dropped,
                                  std::uint32_t coalesced,
                                  const std::vector<SignalSample>& signals) {
    std::uint64_t latest = 0;
    for (const SignalSample& s : signals) {
        latest = std::max(latest, s.ts_ns);
    }
    std::string out;
    out.reserve(112 + 88 * signals.size());
    out += "{\"v\":" + std::to_string(kProtocolVersion);
    out += R"(,"type":"telemetry","seq":)" + std::to_string(seq);
    out += ",\"ts_ns\":" + std::to_string(latest);
    out += ",\"rt_dropped\":" + std::to_string(rt_dropped);
    out += ",\"coalesced\":" + std::to_string(coalesced);
    out += ",\"signals\":[";
    bool first = true;
    for (const SignalSample& s : signals) {
        if (!first) {
            out += ',';
        }
        first = false;
        out += "{\"id\":" + std::to_string(s.id);
        out += ",\"value\":" + std::to_string(s.value);
        out += ",\"seq\":" + std::to_string(s.seq);
        out += ",\"ts_ns\":" + std::to_string(s.ts_ns);
        out += ",\"flags\":" + std::to_string(s.flags) + "}";
    }
    out += "]}";
    return out;
}

}  // namespace telemetry
}  // namespace webhmi
