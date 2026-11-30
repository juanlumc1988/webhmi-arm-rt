// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// A stand-in for the real-time process, so that the bridge and the web side can
// be developed, tested and measured before there is any hardware. It does what
// the real one must do, under the same rules (section 4.2 of the scope):
//
//   * a loop with a fixed period, woken by an absolute-time sleep so that it
//     does not drift, and which after a late wake-up carries on from now
//     instead of running a burst of cycles to catch up;
//   * a fixed amount of work per cycle: at most kMaxCommandsPerCycle command
//     entries are taken, valid or not, however many are waiting;
//   * no allocation, no I/O and no lock in the loop. It talks to the web side
//     only through the bridge channels, none of which can block it;
//   * every command is validated again on this side, whatever the sender did;
//   * it measures what its own calls into the bridge cost, which is the number
//     that matters to a real RT task deciding whether it can afford the bridge.
//
// What it does not do is be real-time: on an ordinary kernel, without a
// priority and an isolated core, its timing is that of any other process. The
// numbers it reports are evidence about the cost of the bridge, not about
// latency guarantees.

#ifndef WEBHMI_RT_SIM_RT_SIM_H
#define WEBHMI_RT_SIM_RT_SIM_H

#include <atomic>
#include <cstdint>
#include <cstdio>

#include "rt_sim/latency_stats.h"
#include "webhmi/bridge/clock.h"
#include "webhmi/bridge/command_channel.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/shm_region.h"

namespace webhmi {
namespace rt_sim {

constexpr std::uint32_t kMaxCommandsPerCycle = 16;

using bridge::monotonic_ns;

struct Config {
    std::uint32_t period_us       = 1000;  // loop period
    std::uint32_t telemetry_every = 1;     // one telemetry event every N cycles
    std::uint32_t signals         = 4;     // signal_id cycles through 0 .. signals-1
};

struct Stats {
    std::uint64_t cycles             = 0;
    std::uint64_t overruns           = 0;  // wake-ups at least a whole period late
    std::uint64_t worst_lateness_ns  = 0;
    std::uint64_t telemetry_accepted = 0;
    std::uint64_t telemetry_rejected = 0;  // the ring was full
    std::uint64_t commands_applied   = 0;  // valid commands taken and acted on
    std::uint64_t commands_rejected  = 0;  // entries that failed this side's own validation
    std::uint64_t setpoint_updates   = 0;
    std::uint64_t minor_faults       = 0;  // page faults taken by the whole run() call
    std::uint64_t timer_overhead_ns =
        0;                        // cost of reading the clock, included in the figures below
    LatencyStats ring_push;       // cost of try_push on the telemetry ring
    LatencyStats status_publish;  // cost of publishing the status snapshot
};

class RtSimulator {
public:
    // `region` is the shared region this side writes telemetry and status to
    // and reads commands and setpoints from. It must outlive the simulator.
    RtSimulator(bridge::SharedRegion* region, const Config& config) noexcept;

    // One cycle of the simulated control loop. `now_ns` is the time of the
    // cycle and `lateness_ns` how late the wake-up was against its schedule.
    // Taking both as arguments is what lets tests drive the loop without
    // depending on real time.
    void step(std::uint64_t now_ns, std::uint64_t lateness_ns) noexcept;

    // Runs cycles at the configured period until `stop` becomes true, or until
    // `duration_ns` have passed (0 means no limit).
    void run(const std::atomic<bool>& stop, std::uint64_t duration_ns) noexcept;

    const Stats& stats() const noexcept { return stats_; }
    const bridge::Setpoints& setpoints() const noexcept { return region_->setpoints().latest(); }

private:
    // Acts on a command that has passed validation.
    void apply(const bridge::Command& command) noexcept;

    bridge::SharedRegion* region_;
    bridge::CommandReceiver receiver_;
    Config config_;
    Stats stats_;
    std::uint32_t event_sequence_ = 0;
    std::uint32_t mode_           = 0;
};

// Writes the human-readable summary of a run.
void print_report(std::FILE* out, const Config& config, const Stats& stats,
                  std::uint32_t ring_high_water, std::uint32_t ring_capacity);

// Process set-up for the real thing. Each returns whether it worked and, when
// it did not, why in errno; none is fatal to the simulator, which still runs,
// only without that property.
bool set_fifo_priority(int priority);
bool pin_to_cpu(int cpu);
bool lock_all_memory();

}  // namespace rt_sim
}  // namespace webhmi

#endif  // WEBHMI_RT_SIM_RT_SIM_H
