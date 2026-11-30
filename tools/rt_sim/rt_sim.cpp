// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "rt_sim/rt_sim.h"

#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>  // NOLINT(modernize-deprecated-headers): clock_nanosleep is POSIX, not in <ctime>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>

#include "rt_sim/latency_stats.h"
#include "webhmi/bridge/command_channel.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/shm_region.h"

namespace webhmi {
namespace rt_sim {

namespace {

// The smallest gap between two consecutive clock reads: what reading the clock
// costs, and so what every figure measured with a pair of reads includes.
std::uint64_t measure_timer_overhead() noexcept {
    std::uint64_t smallest = UINT64_MAX;
    for (int i = 0; i < 1000; ++i) {
        const std::uint64_t a = monotonic_ns();
        const std::uint64_t b = monotonic_ns();
        smallest              = std::min(smallest, b - a);
    }
    return smallest;
}

std::uint64_t minor_faults_so_far() noexcept {
    struct rusage usage;
    if (::getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0;
    }
    return static_cast<std::uint64_t>(usage.ru_minflt);
}

}  // namespace

RtSimulator::RtSimulator(bridge::SharedRegion* region, const Config& config) noexcept
    : region_(region), receiver_(&region->commands()), config_(config) {
    stats_.timer_overhead_ns = measure_timer_overhead();
    // Zero would divide by zero below; "every 0 cycles" has no other sensible reading.
    config_.telemetry_every = std::max<std::uint32_t>(config_.telemetry_every, 1);
    config_.signals         = std::max<std::uint32_t>(config_.signals, 1);
    config_.period_us       = std::max<std::uint32_t>(config_.period_us, 1);
}

void RtSimulator::apply(const bridge::Command& command) noexcept {
    switch (static_cast<bridge::CommandType>(command.type)) {
    case bridge::CommandType::kSetMode:
        mode_ = static_cast<std::uint32_t>(command.argument);
        break;
    case bridge::CommandType::kResetCounters:
        stats_.worst_lateness_ns  = 0;
        stats_.overruns           = 0;
        stats_.telemetry_rejected = 0;
        break;
    case bridge::CommandType::kNop:
        break;
    }
    ++stats_.commands_applied;
}

void RtSimulator::step(std::uint64_t now_ns, std::uint64_t lateness_ns) noexcept {
    const std::uint64_t cycle     = stats_.cycles++;
    const std::uint64_t period_ns = static_cast<std::uint64_t>(config_.period_us) * 1000ULL;

    stats_.worst_lateness_ns = std::max(stats_.worst_lateness_ns, lateness_ns);
    if (lateness_ns >= period_ns) {
        ++stats_.overruns;
    }

    // Web -> RT. The latest setpoints, if there are new ones: one atomic exchange.
    if (region_->setpoints().update()) {
        ++stats_.setpoint_updates;
    }

    // Web -> RT. Commands, a bounded number per cycle: a flood on the web side,
    // valid or not, must not make this cycle longer. Each poll takes exactly one
    // entry; what is not taken now waits in the ring. The receiver checks every
    // command again, whatever the sender did.
    bridge::Command command;
    for (std::uint32_t i = 0; i < kMaxCommandsPerCycle; ++i) {
        const bridge::PollResult polled = receiver_.poll(&command);
        if (polled == bridge::PollResult::kEmpty) {
            break;
        }
        if (polled == bridge::PollResult::kRejected) {
            ++stats_.commands_rejected;
        } else {
            apply(command);
        }
    }

    // RT -> web. Telemetry. A full ring costs a counter, never time.
    if (cycle % config_.telemetry_every == 0) {
        bridge::TelemetryEvent event;
        event.timestamp_ns = now_ns;
        event.sequence     = event_sequence_++;
        event.signal_id    = static_cast<std::uint16_t>(event.sequence % config_.signals);
        event.flags        = 0;
        event.value        = static_cast<std::int64_t>(cycle) * 1000 + event.signal_id;

        const std::uint64_t before = monotonic_ns();
        const bool accepted        = region_->telemetry().try_push(event);
        stats_.ring_push.record(monotonic_ns() - before);
        if (accepted) {
            ++stats_.telemetry_accepted;
        } else {
            ++stats_.telemetry_rejected;
        }
    }

    // RT -> web. The latest status.
    bridge::Status status;
    status.timestamp_ns        = now_ns;
    status.cycle_count         = stats_.cycles;
    status.worst_lateness_ns   = stats_.worst_lateness_ns;
    status.mode                = mode_;
    status.flags               = 0;
    status.commands_applied    = static_cast<std::uint32_t>(stats_.commands_applied);
    status.commands_rejected   = static_cast<std::uint32_t>(stats_.commands_rejected);
    const std::uint64_t before = monotonic_ns();
    region_->status().publish(status);
    stats_.status_publish.record(monotonic_ns() - before);
}

void RtSimulator::run(const std::atomic<bool>& stop, std::uint64_t duration_ns) noexcept {
    const std::uint64_t period_ns    = static_cast<std::uint64_t>(config_.period_us) * 1000ULL;
    const std::uint64_t faults_start = minor_faults_so_far();
    const std::uint64_t start        = monotonic_ns();
    std::uint64_t next               = start + period_ns;

    while (!stop.load(std::memory_order_relaxed)) {
        if (duration_ns != 0 && monotonic_ns() - start >= duration_ns) {
            break;
        }

        // Absolute time, so the period does not drift by the time each cycle
        // takes; EINTR (a signal) just means sleep again until the same instant.
        struct timespec until;
        until.tv_sec  = static_cast<time_t>(next / 1000000000ULL);
        until.tv_nsec = static_cast<long>(next % 1000000000ULL);
        while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr) == EINTR) {
        }

        const std::uint64_t now      = monotonic_ns();
        const std::uint64_t lateness = now > next ? now - next : 0;
        step(now, lateness);

        next += period_ns;
        if (now >= next) {
            // At least a whole period behind. Skip the cycles that were missed
            // (they are counted as an overrun) instead of running them back to
            // back, which would only make the next deadline worse.
            next = now + period_ns;
        }
    }
    stats_.minor_faults = minor_faults_so_far() - faults_start;
}

namespace {

// One line of the report for one measured operation.
void print_operation(std::FILE* out, const char* name, const LatencyStats& s) {
    std::fprintf(out, "  %-16s %10llu %8llu %8llu %8llu %8llu %10llu\n", name,
                 static_cast<unsigned long long>(s.count()),
                 static_cast<unsigned long long>(s.mean()),
                 static_cast<unsigned long long>(s.percentile(0.50)),
                 static_cast<unsigned long long>(s.percentile(0.99)),
                 static_cast<unsigned long long>(s.percentile(0.999)),
                 static_cast<unsigned long long>(s.max()));
}

}  // namespace

void print_report(std::FILE* out, const Config& config, const Stats& stats,
                  std::uint32_t ring_high_water, std::uint32_t ring_capacity) {
    std::fprintf(out, "rt-sim: %llu cycles at a period of %u us, %llu overruns\n",
                 static_cast<unsigned long long>(stats.cycles), config.period_us,
                 static_cast<unsigned long long>(stats.overruns));
    std::fprintf(out, "wake-up lateness, worst: %llu ns\n",
                 static_cast<unsigned long long>(stats.worst_lateness_ns));
    std::fprintf(out, "telemetry: %llu pushed, %llu rejected (ring high-water %u of %u)\n",
                 static_cast<unsigned long long>(stats.telemetry_accepted),
                 static_cast<unsigned long long>(stats.telemetry_rejected), ring_high_water,
                 ring_capacity);
    std::fprintf(out, "commands: %llu applied, %llu rejected; setpoint updates: %llu\n",
                 static_cast<unsigned long long>(stats.commands_applied),
                 static_cast<unsigned long long>(stats.commands_rejected),
                 static_cast<unsigned long long>(stats.setpoint_updates));
    std::fprintf(out, "minor page faults during the run: %llu\n",
                 static_cast<unsigned long long>(stats.minor_faults));
    std::fprintf(out, "cost on the RT side, in ns (percentiles are upper bounds, within 2x;\n");
    std::fprintf(out, "each figure includes about %llu ns for reading the clock twice):\n",
                 static_cast<unsigned long long>(stats.timer_overhead_ns));
    std::fprintf(out, "  %-16s %10s %8s %8s %8s %8s %10s\n", "operation", "count", "mean", "p50",
                 "p99", "p99.9", "max");
    print_operation(out, "telemetry push", stats.ring_push);
    print_operation(out, "status publish", stats.status_publish);
}

bool set_fifo_priority(int priority) {
    if (priority < 1 || priority > 99) {
        errno = EINVAL;
        return false;
    }
    struct sched_param param;
    param.sched_priority = priority;
    return ::sched_setscheduler(0, SCHED_FIFO, &param) == 0;
}

bool pin_to_cpu(int cpu) {
    if (cpu < 0 || cpu >= CPU_SETSIZE) {
        errno = EINVAL;
        return false;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return ::sched_setaffinity(0, sizeof(set), &set) == 0;
}

bool lock_all_memory() {
    return ::mlockall(MCL_CURRENT | MCL_FUTURE) == 0;
}

}  // namespace rt_sim
}  // namespace webhmi
