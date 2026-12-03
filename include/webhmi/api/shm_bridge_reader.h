// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The IBridgeReader over the shared-memory region of the bridge.
//
// The web process may start before the RT process, after it, or outlive a
// restart of it, so the reader does not attach once and keep the mapping:
//
//   * If the region is not there, it is looked for again, no more often than
//     `retry_interval_ms`, from the calls to read() themselves (no thread of its
//     own), and the answer meanwhile is "not connected".
//   * If it is attached but the RT side has gone quiet (no status, or one older
//     than `reattach_after_ms`), it tries to attach again, at the same rate. An
//     RT process that restarted by creating a new region leaves the old mapping
//     pointing at a file nobody writes; this is what finds the new one.
//
// Reading is bounded: the status seqlock is tried a fixed number of times and
// then given up, so a writer stuck mid-write shows as "no status" rather than
// holding the HTTP worker. The mutex only serialises the web side's own threads;
// the RT side never touches it.
//
// It is also the commander: the command ring has one producer, so the sender is used under the
// same mutex, which also guards the remapping, and it never holds a pointer into a mapping that
// was replaced (a new region gets a new sender; the ids go on from where they were).

#ifndef WEBHMI_API_SHM_BRIDGE_READER_H
#define WEBHMI_API_SHM_BRIDGE_READER_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/bridge/command_channel.h"
#include "webhmi/bridge/shm_region.h"

namespace webhmi {
namespace api {

class ShmBridgeReader final : public IBridgeReader, public IBridgeCommander {
public:
    struct Options {
        std::string region_name         = "/webhmi";
        std::uint64_t retry_interval_ms = 500;   // between attempts to attach
        std::uint64_t reattach_after_ms = 2000;  // a status older than this triggers an attempt
        std::uint32_t status_read_tries = 100;   // attempts at a consistent read of the seqlock
    };

    using Clock = std::function<std::uint64_t()>;

    // `clock` returns nanoseconds on the bridge's clock; the default is the
    // bridge's own (CLOCK_MONOTONIC). Tests pass their own to control time.
    explicit ShmBridgeReader(Options options, Clock clock = Clock());

    BridgeSnapshot read() override;
    std::size_t drain_telemetry(bridge::TelemetryEvent* out, std::size_t max) override;
    CommandReceipt send(bridge::CommandType type, std::int64_t argument) override;

private:
    BridgeSnapshot read_locked(std::uint64_t now_ns);

    const Options options_;
    const Clock clock_;

    std::mutex mutex_;
    bridge::SharedRegion region_;
    bool attempted_                = false;
    std::uint64_t last_attempt_ns_ = 0;

    // The producer of the command ring of the mapping in `region_`; made at the first command
    // after the region was attached, and dropped when it is replaced.
    std::unique_ptr<bridge::CommandSender> sender_;
    std::uint32_t next_command_id_ = 1;
};

}  // namespace api
}  // namespace webhmi

#endif  // WEBHMI_API_SHM_BRIDGE_READER_H
