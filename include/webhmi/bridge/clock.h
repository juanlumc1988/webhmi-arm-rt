// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The time source of the bridge: CLOCK_MONOTONIC, in nanoseconds. Every
// timestamp that crosses the bridge (telemetry events, commands, the status
// snapshot) is taken from this clock, so that the two processes' stamps can be
// compared. C++11 (docs/adr/0001).

#ifndef WEBHMI_BRIDGE_CLOCK_H
#define WEBHMI_BRIDGE_CLOCK_H

#include <time.h>  // NOLINT(modernize-deprecated-headers): clock_gettime and CLOCK_MONOTONIC are POSIX, not in <ctime>

#include <cstdint>

namespace webhmi {
namespace bridge {

inline std::uint64_t monotonic_ns() noexcept {
    struct timespec ts;
    ::clock_gettime(CLOCK_MONOTONIC, &ts);  // NOLINT(misc-include-cleaner)
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec);
}

}  // namespace bridge
}  // namespace webhmi

#endif  // WEBHMI_BRIDGE_CLOCK_H
