// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// webhmi-bench-transport: what it costs the real-time side to hand one event to
// the web side, through the two transports the scope document (section 4.2)
// leaves open:
//
//   shm ring     the SPSC ring in shared memory, which is what the bridge uses
//   unix socket  an AF_UNIX datagram socket written with send(MSG_DONTWAIT), the
//                "simpler alternative if the rate is low"
//
// in the two situations that matter:
//
//   consumer draining   the web side keeps up
//   consumer stalled    the web side has stopped reading (a hung browser, a
//                       stopped process, a debugger), so the queue fills
//
// What is timed is the producer's call alone, one event at a time, because that
// is the only part that runs in the RT process. The consumer runs in another
// thread of this process. This is a comparison of two mechanisms on one machine,
// not a measurement of any RT system: on a general-purpose kernel the maxima
// include being scheduled out, and the absolute numbers are the host's.

#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>

#include "rt_sim/latency_stats.h"
#include "webhmi/bridge/clock.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/spsc_ring.h"

namespace {

using webhmi::bridge::monotonic_ns;
using webhmi::bridge::SpscRing;
using webhmi::bridge::TelemetryEvent;
using webhmi::rt_sim::LatencyStats;

constexpr std::uint32_t kRingSlots = 1024;

struct Outcome {
    LatencyStats accepted;
    LatencyStats refused;
    std::uint64_t consumed = 0;
};

void row(const char* transport, const char* scenario, const char* outcome, const LatencyStats& s) {
    if (s.count() == 0) {
        return;
    }
    std::printf("%-12s %-18s %-9s %9llu %7llu %7llu %7llu %8llu %9llu\n", transport, scenario,
                outcome, static_cast<unsigned long long>(s.count()),
                static_cast<unsigned long long>(s.mean()),
                static_cast<unsigned long long>(s.percentile(0.50)),
                static_cast<unsigned long long>(s.percentile(0.99)),
                static_cast<unsigned long long>(s.percentile(0.999)),
                static_cast<unsigned long long>(s.max()));
}

TelemetryEvent event_number(std::uint32_t n) {
    TelemetryEvent e{};
    e.sequence     = n;
    e.timestamp_ns = n;
    return e;
}

// ---- shared-memory ring ----------------------------------------------------

Outcome bench_ring(std::uint32_t ops, bool consumer_draining) {
    const auto bytes = static_cast<std::size_t>(SpscRing<TelemetryEvent>::bytes_for(kRingSlots));
    void* memory     = ::operator new(bytes, std::align_val_t{webhmi::bridge::kCacheLine});
    SpscRing<TelemetryEvent> producer;
    SpscRing<TelemetryEvent> consumer;
    SpscRing<TelemetryEvent>::create(memory, bytes, kRingSlots, &producer);
    SpscRing<TelemetryEvent>::attach(memory, bytes, kRingSlots, &consumer);

    Outcome out;
    std::atomic<bool> done{false};
    std::uint64_t consumed = 0;
    std::thread reader;
    if (consumer_draining) {
        reader = std::thread([&] {
            TelemetryEvent e;
            while (!done.load(std::memory_order_acquire) || consumer.size() != 0) {
                if (consumer.try_pop(&e)) {
                    ++consumed;
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }
    for (std::uint32_t i = 0; i < ops; ++i) {
        const TelemetryEvent e     = event_number(i);
        const std::uint64_t before = monotonic_ns();
        const bool ok              = producer.try_push(e);
        const std::uint64_t cost   = monotonic_ns() - before;
        (ok ? out.accepted : out.refused).record(cost);
    }
    done.store(true, std::memory_order_release);
    if (reader.joinable()) {
        reader.join();
    }
    out.consumed = consumed;
    ::operator delete(memory, std::align_val_t{webhmi::bridge::kCacheLine});
    return out;
}

// ---- unix datagram socket --------------------------------------------------

Outcome bench_socket(std::uint32_t ops, bool consumer_draining) {
    int fds[2];
    if (::socketpair(AF_UNIX, SOCK_DGRAM, 0, fds) != 0) {
        std::perror("socketpair");
        ::_exit(1);  // nothing to clean up yet, and exit() is not thread-safe
    }
    Outcome out;
    std::atomic<bool> done{false};
    std::uint64_t consumed = 0;
    std::thread reader;
    if (consumer_draining) {
        reader = std::thread([&] {
            TelemetryEvent e;
            for (;;) {
                const ssize_t n = ::recv(fds[1], &e, sizeof(e), MSG_DONTWAIT);
                if (n > 0) {
                    ++consumed;
                } else if (done.load(std::memory_order_acquire)) {
                    return;
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }
    for (std::uint32_t i = 0; i < ops; ++i) {
        const TelemetryEvent e     = event_number(i);
        const std::uint64_t before = monotonic_ns();
        const ssize_t n            = ::send(fds[0], &e, sizeof(e), MSG_DONTWAIT);
        const std::uint64_t cost   = monotonic_ns() - before;
        (n > 0 ? out.accepted : out.refused).record(cost);
    }
    // Give the reader a moment to take what is queued before telling it to stop.
    ::usleep(20000);
    done.store(true, std::memory_order_release);
    if (reader.joinable()) {
        reader.join();
    }
    out.consumed = consumed;
    ::close(fds[0]);
    ::close(fds[1]);
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint32_t ops = 200000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--ops") == 0 && i + 1 < argc) {
            ops = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else {
            std::fprintf(stderr, "usage: webhmi-bench-transport [--ops N]\n");
            return std::strcmp(argv[i], "--help") == 0 ? 0 : 2;
        }
    }
    if (ops == 0) {
        std::fprintf(stderr, "webhmi-bench-transport: --ops must be positive\n");
        return 2;
    }

    std::printf("Cost of one send on the producer (RT) side, in ns; %u events of %zu bytes.\n"
                "Percentiles are upper bounds, within 2x. The ring has %u slots.\n\n",
                ops, sizeof(TelemetryEvent), kRingSlots);
    std::printf("%-12s %-18s %-9s %9s %7s %7s %7s %8s %9s\n", "transport", "scenario", "outcome",
                "count", "mean", "p50", "p99", "p99.9", "max");

    const Outcome ring_draining   = bench_ring(ops, true);
    const Outcome socket_draining = bench_socket(ops, true);
    row("shm ring", "consumer draining", "accepted", ring_draining.accepted);
    row("shm ring", "consumer draining", "refused", ring_draining.refused);
    row("unix socket", "consumer draining", "accepted", socket_draining.accepted);
    row("unix socket", "consumer draining", "refused", socket_draining.refused);

    const Outcome ring_stalled   = bench_ring(ops, false);
    const Outcome socket_stalled = bench_socket(ops, false);
    row("shm ring", "consumer stalled", "accepted", ring_stalled.accepted);
    row("shm ring", "consumer stalled", "refused", ring_stalled.refused);
    row("unix socket", "consumer stalled", "accepted", socket_stalled.accepted);
    row("unix socket", "consumer stalled", "refused", socket_stalled.refused);

    std::printf("\nDelivered to the consumer while draining: ring %llu of %u, socket %llu of %u.\n",
                static_cast<unsigned long long>(ring_draining.consumed), ops,
                static_cast<unsigned long long>(socket_draining.consumed), ops);
    return 0;
}
