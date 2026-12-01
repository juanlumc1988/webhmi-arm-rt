// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/api/shm_bridge_reader.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/bridge/clock.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/seqlock.h"
#include "webhmi/bridge/shm_region.h"
#include "webhmi/bridge/spsc_ring.h"

namespace webhmi {
namespace api {

ShmBridgeReader::ShmBridgeReader(Options options, Clock clock)
    : options_(std::move(options)),
      clock_(clock ? std::move(clock) : Clock([] { return bridge::monotonic_ns(); })) {}

BridgeSnapshot ShmBridgeReader::read_locked(std::uint64_t now_ns) {
    BridgeSnapshot snapshot;
    snapshot.read_at_ns = now_ns;
    if (!region_.valid()) {
        return snapshot;
    }
    snapshot.connected = true;

    const bridge::SpscRing<bridge::TelemetryEvent>& ring = region_.telemetry();
    snapshot.telemetry.queued                            = ring.size();
    snapshot.telemetry.dropped                           = ring.dropped();
    snapshot.telemetry.high_water                        = ring.high_water();
    snapshot.telemetry.capacity                          = ring.capacity();

    // Nothing has been published until the counter says so: the payload before
    // that is the zeroes the region was created with, which is not a status.
    const bridge::Seqlock<bridge::Status>& status = region_.status();
    snapshot.has_status                           = status.publish_count() != 0 &&
                          status.try_read(&snapshot.status, options_.status_read_tries);
    return snapshot;
}

std::size_t ShmBridgeReader::drain_telemetry(bridge::TelemetryEvent* out, std::size_t max) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!region_.valid()) {
        return 0;
    }
    bridge::SpscRing<bridge::TelemetryEvent>& ring = region_.telemetry();
    std::size_t taken                              = 0;
    while (taken < max && ring.try_pop(&out[taken])) {
        ++taken;
    }
    return taken;
}

BridgeSnapshot ShmBridgeReader::read() {
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t now = clock_();

    BridgeSnapshot snapshot = read_locked(now);

    // Is the RT side missing, or quiet for so long that the mapping may be of a
    // region it no longer writes?
    const std::uint64_t quiet_after_ns = options_.reattach_after_ms * 1000000ULL;
    const bool age_known               = snapshot.has_status;
    const std::uint64_t age_ns =
        age_known && now > snapshot.status.timestamp_ns ? now - snapshot.status.timestamp_ns : 0;
    const bool lost = !snapshot.connected || !snapshot.has_status || age_ns > quiet_after_ns;

    const std::uint64_t retry_ns = options_.retry_interval_ms * 1000000ULL;
    if (lost && (!attempted_ || now - last_attempt_ns_ >= retry_ns)) {
        attempted_       = true;
        last_attempt_ns_ = now;
        bridge::SharedRegion fresh;
        if (bridge::SharedRegion::attach(options_.region_name.c_str(), &fresh, 0).ok()) {
            region_  = std::move(fresh);
            snapshot = read_locked(now);
        }
    }
    return snapshot;
}

}  // namespace api
}  // namespace webhmi
