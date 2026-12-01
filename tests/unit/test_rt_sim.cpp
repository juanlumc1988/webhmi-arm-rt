// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "rt_sim/rt_sim.h"

#include <sched.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "webhmi/bridge/command_channel.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/shm_region.h"

using namespace webhmi::bridge;  // NOLINT(google-build-using-namespace)
using namespace webhmi::rt_sim;  // NOLINT(google-build-using-namespace)

// ---------------------------------------------------------------------------
// Counting allocations. The real-time loop must not allocate (section 4.2 of the
// scope), and the way to check it is to count calls to operator new while it
// runs. Replacing the global operators affects the whole test binary, so the
// counter only counts while a scope asks it to. It sees C++ allocations (new,
// containers, strings); it does not see a raw malloc() made by C code.
//
// Under a sanitizer the runtime owns operator new and delete, and replacing
// them is either refused by the linker (ThreadSanitizer's runtime is a static
// archive that defines them) or fragile, so there the operators are left alone
// and the two tests that need the counter are skipped. The ordinary builds, in
// debug and optimised, run them.
// ---------------------------------------------------------------------------
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
#define WEBHMI_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#define WEBHMI_SANITIZED 1
#endif
#endif

namespace {

std::atomic<std::size_t> g_allocations{0};
std::atomic<bool> g_counting{false};

class AllocationScope {
public:
    AllocationScope() {
        g_allocations.store(0);
        g_counting.store(true);
    }
    ~AllocationScope() { g_counting.store(false); }
    AllocationScope(const AllocationScope&)            = delete;
    AllocationScope& operator=(const AllocationScope&) = delete;
    static std::size_t count() { return g_allocations.load(); }
};

}  // namespace

#ifndef WEBHMI_SANITIZED
// Not inlined: GCC otherwise sees the free() inside a delete that follows a
// new it knows nothing about, and reports a mismatch that is not there.
// NOLINTBEGIN(misc-new-delete-overloads,cppcoreguidelines-no-malloc,hicpp-no-malloc)
__attribute__((noinline)) void* operator new(std::size_t size) {
    if (g_counting.load(std::memory_order_relaxed)) {
        g_allocations.fetch_add(1, std::memory_order_relaxed);
    }
    void* p = std::malloc(size != 0 ? size : 1);
    if (p == nullptr) {
        throw std::bad_alloc();
    }
    return p;
}
__attribute__((noinline)) void* operator new[](std::size_t size) {
    return ::operator new(size);
}
__attribute__((noinline)) void operator delete(void* p) noexcept {
    std::free(p);
}
__attribute__((noinline)) void operator delete(void* p, std::size_t /*size*/) noexcept {
    std::free(p);
}
__attribute__((noinline)) void operator delete[](void* p) noexcept {
    std::free(p);
}
__attribute__((noinline)) void operator delete[](void* p, std::size_t /*size*/) noexcept {
    std::free(p);
}
// NOLINTEND(misc-new-delete-overloads,cppcoreguidelines-no-malloc,hicpp-no-malloc)
#endif

namespace {

std::string unique_name() {
    static std::atomic<int> counter{0};
    return "/webhmi-rtsim-" + std::to_string(::getpid()) + "-" + std::to_string(counter++);
}

// The RT side (the simulator's region) and the web side (a second mapping).
struct Pair {
    explicit Pair(std::uint32_t telemetry_slots = 1024) : name(unique_name()) {
        CreateOptions options;
        options.layout.telemetry_slots = telemetry_slots;
        EXPECT_TRUE(SharedRegion::create(name.c_str(), options, &rt).ok());
        EXPECT_TRUE(SharedRegion::attach(name.c_str(), &web).ok());
    }
    std::string name;
    SharedRegion rt;
    SharedRegion web;
};

// Whether a status from waitpid() says the child exited normally with `code`.
// The macros belong to <sys/wait.h>; the checker attributes them to an internal
// glibc header and asks for it, which no one should include.
bool exited_with(int wstatus, int code) {
    return WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == code;  // NOLINT(misc-include-cleaner)
}

// A valid command (a nop) with the given id. Id 0 is not valid.
Command command_with_id(std::uint32_t id) {
    Command c{};
    c.id = id;
    return c;
}

// A command of any shape, written straight into the ring as a damaged or
// hostile web side could, without going through the sender's validation.
Command raw_command(std::uint32_t id, std::uint16_t type, std::int64_t argument,
                    std::uint16_t reserved = 0) {
    Command c{};
    c.id       = id;
    c.type     = type;
    c.argument = argument;
    c.reserved = reserved;
    return c;
}

}  // namespace

TEST(RtSimulatorStep, PublishesStatusAndTelemetryEveryCycle) {
    Pair p;
    RtSimulator sim(&p.rt, Config());

    for (std::uint64_t i = 0; i < 100; ++i) {
        sim.step(1000 * (i + 1), 0);
    }

    Status status{};
    ASSERT_TRUE(p.web.status().try_read(&status));
    EXPECT_EQ(status.cycle_count, 100U);
    EXPECT_EQ(status.timestamp_ns, 100000U);
    EXPECT_EQ(status.commands_applied, 0U);

    for (std::uint32_t i = 0; i < 100; ++i) {
        TelemetryEvent e{};
        ASSERT_TRUE(p.web.telemetry().try_pop(&e)) << "event " << i;
        EXPECT_EQ(e.sequence, i);
        EXPECT_EQ(e.timestamp_ns, 1000U * (i + 1));
        EXPECT_EQ(e.signal_id, i % 4U);
        EXPECT_EQ(e.value, static_cast<std::int64_t>(i) * 1000 + (i % 4));
    }
    TelemetryEvent extra{};
    EXPECT_FALSE(p.web.telemetry().try_pop(&extra));
    EXPECT_EQ(sim.stats().telemetry_accepted, 100U);
    EXPECT_EQ(sim.stats().telemetry_rejected, 0U);
}

TEST(RtSimulatorStep, TelemetryEveryNCyclesKeepsASequenceWithoutGaps) {
    Pair p;
    Config config;
    config.telemetry_every = 4;
    RtSimulator sim(&p.rt, config);
    for (std::uint64_t i = 0; i < 20; ++i) {
        sim.step(i, 0);
    }
    EXPECT_EQ(sim.stats().telemetry_accepted, 5U);  // cycles 0, 4, 8, 12, 16
    for (std::uint32_t i = 0; i < 5; ++i) {
        TelemetryEvent e{};
        ASSERT_TRUE(p.web.telemetry().try_pop(&e));
        EXPECT_EQ(e.sequence, i);
        EXPECT_EQ(e.value, static_cast<std::int64_t>(i) * 4000 + (i % 4));
    }
}

TEST(RtSimulatorStep, ZeroSettingsAreTreatedAsOneRatherThanDividingByZero) {
    Pair p;
    Config config;
    config.telemetry_every = 0;
    config.signals         = 0;
    config.period_us       = 0;
    RtSimulator sim(&p.rt, config);
    sim.step(1, 0);
    sim.step(2, 0);
    EXPECT_EQ(sim.stats().telemetry_accepted, 2U);
}

// The point of the lossy ring: a web side that is not reading costs the RT side
// a counter, and nothing else. Every cycle still completes.
TEST(RtSimulatorStep, ASlowWebSideNeverStopsTheLoop) {
    Pair p(8);
    RtSimulator sim(&p.rt, Config());
    for (std::uint64_t i = 0; i < 100; ++i) {
        sim.step(i, 0);
    }
    EXPECT_EQ(sim.stats().cycles, 100U);
    EXPECT_EQ(sim.stats().telemetry_accepted, 8U);
    EXPECT_EQ(sim.stats().telemetry_rejected, 92U);
    EXPECT_EQ(p.rt.telemetry().dropped(), 92U) << "the ring and the simulator agree";

    // What was kept is the oldest: the first 8 events, intact.
    for (std::uint32_t i = 0; i < 8; ++i) {
        TelemetryEvent e{};
        ASSERT_TRUE(p.web.telemetry().try_pop(&e));
        EXPECT_EQ(e.sequence, i);
    }

    // And the status is still current.
    Status status{};
    ASSERT_TRUE(p.web.status().try_read(&status));
    EXPECT_EQ(status.cycle_count, 100U);
}

TEST(RtSimulatorStep, TakesABoundedNumberOfCommandsPerCycle) {
    Pair p;
    RtSimulator sim(&p.rt, Config());
    for (std::uint32_t i = 0; i < 40; ++i) {
        ASSERT_TRUE(p.web.commands().try_push(command_with_id(i + 1)));
    }

    sim.step(1, 0);
    EXPECT_EQ(sim.stats().commands_applied, kMaxCommandsPerCycle);
    sim.step(2, 0);
    EXPECT_EQ(sim.stats().commands_applied, 2U * kMaxCommandsPerCycle);
    sim.step(3, 0);
    EXPECT_EQ(sim.stats().commands_applied, 40U) << "the last cycle takes what is left";
    sim.step(4, 0);
    EXPECT_EQ(sim.stats().commands_applied, 40U);

    Status status{};
    ASSERT_TRUE(p.web.status().try_read(&status));
    EXPECT_EQ(status.commands_applied, 40U);
}

TEST(RtSimulatorStep, TakesNewSetpointsOnceAndOnlyWhenThereAreNew) {
    Pair p;
    RtSimulator sim(&p.rt, Config());

    sim.step(1, 0);
    EXPECT_EQ(sim.stats().setpoint_updates, 0U);

    Setpoints sp{};
    sp.values[0] = 11;
    p.web.setpoints().publish(sp);
    sim.step(2, 0);
    EXPECT_EQ(sim.stats().setpoint_updates, 1U);
    EXPECT_EQ(sim.setpoints().values[0], 11);

    sim.step(3, 0);
    EXPECT_EQ(sim.stats().setpoint_updates, 1U) << "nothing new, nothing taken";
    EXPECT_EQ(sim.setpoints().values[0], 11) << "but the value stays";
}

TEST(RtSimulatorStep, ReportsTheWorstLatenessAndCountsWholePeriodsAsOverruns) {
    Pair p;
    Config config;
    config.period_us = 1000;
    RtSimulator sim(&p.rt, config);

    sim.step(1, 5000);
    sim.step(2, 100);
    EXPECT_EQ(sim.stats().worst_lateness_ns, 5000U);
    EXPECT_EQ(sim.stats().overruns, 0U) << "5 us late is not a missed period";

    sim.step(3, 1000000);  // exactly one period late
    sim.step(4, 3500000);
    EXPECT_EQ(sim.stats().overruns, 2U);
    EXPECT_EQ(sim.stats().worst_lateness_ns, 3500000U);

    Status status{};
    ASSERT_TRUE(p.web.status().try_read(&status));
    EXPECT_EQ(status.worst_lateness_ns, 3500000U) << "the web side sees the same figure";
}

TEST(RtSimulatorStep, MeasuresWhatItsCallsCost) {
    Pair p;
    RtSimulator sim(&p.rt, Config());
    for (std::uint64_t i = 0; i < 500; ++i) {
        sim.step(i, 0);
    }
    const Stats& s = sim.stats();
    EXPECT_EQ(s.ring_push.count(), 500U);
    EXPECT_EQ(s.status_publish.count(), 500U);
    EXPECT_GE(s.ring_push.max(), s.ring_push.mean());
    EXPECT_GE(s.ring_push.percentile(1.0), s.ring_push.percentile(0.5));
    EXPECT_LT(s.timer_overhead_ns, 1000000U) << "reading the clock cannot cost a millisecond";

    // Only cycles that push telemetry are timed for the ring.
    Pair q;
    Config sparse;
    sparse.telemetry_every = 10;
    RtSimulator sim2(&q.rt, sparse);
    for (std::uint64_t i = 0; i < 100; ++i) {
        sim2.step(i, 0);
    }
    EXPECT_EQ(sim2.stats().ring_push.count(), 10U);
    EXPECT_EQ(sim2.stats().status_publish.count(), 100U);
}

TEST(RtSimulatorStep, AppliesAModeChangeAndReportsItInTheStatus) {
    Pair p;
    RtSimulator sim(&p.rt, Config());
    CommandSender sender(&p.web.commands());

    sim.step(1, 0);
    Status status{};
    ASSERT_TRUE(p.web.status().try_read(&status));
    EXPECT_EQ(status.mode, 0U);

    ASSERT_EQ(sender.send(CommandType::kSetMode, 2), SendResult::kQueued);
    sim.step(2, 0);
    ASSERT_TRUE(p.web.status().try_read(&status));
    EXPECT_EQ(status.mode, 2U);
    EXPECT_EQ(status.commands_applied, 1U);
    EXPECT_EQ(status.commands_rejected, 0U);

    ASSERT_EQ(sender.send(CommandType::kSetMode, 3), SendResult::kQueued);
    ASSERT_EQ(sender.send(CommandType::kSetMode, 1), SendResult::kQueued);
    sim.step(3, 0);
    ASSERT_TRUE(p.web.status().try_read(&status));
    EXPECT_EQ(status.mode, 1U) << "commands are applied in the order they were sent";
}

TEST(RtSimulatorStep, ResetCountersStartsTheWorstCaseFiguresAgainFromZero) {
    Pair p;
    Config config;
    config.period_us = 1000;
    RtSimulator sim(&p.rt, config);
    CommandSender sender(&p.web.commands());

    sim.step(1, 5000000);  // a missed period and a bad worst case
    EXPECT_EQ(sim.stats().overruns, 1U);
    EXPECT_EQ(sim.stats().worst_lateness_ns, 5000000U);

    ASSERT_EQ(sender.send(CommandType::kResetCounters, 0), SendResult::kQueued);
    sim.step(2, 10);
    EXPECT_EQ(sim.stats().overruns, 0U);
    EXPECT_EQ(sim.stats().worst_lateness_ns, 0U)
        << "the reset is applied after this cycle's lateness was taken, so it clears that too";
    Status status{};
    ASSERT_TRUE(p.web.status().try_read(&status));
    EXPECT_EQ(status.worst_lateness_ns, 0U);

    sim.step(3, 7);  // and the figures measure again from here
    EXPECT_EQ(sim.stats().worst_lateness_ns, 7U);
}

// What arrives through shared memory is not trusted because the other side was
// meant to have checked it: these never went through a CommandSender.
TEST(RtSimulatorStep, EntriesThatFailItsOwnValidationNeverReachTheLoopAndAreCounted) {
    Pair p;
    RtSimulator sim(&p.rt, Config());

    const Command hostile[] = {
        raw_command(0, 0, 0),     // id 0
        raw_command(5, 99, 0),    // unknown type
        raw_command(6, 1, 77),    // mode out of range
        raw_command(7, 1, -1),    // negative mode
        raw_command(8, 0, 3),     // a nop with an argument
        raw_command(9, 0, 0, 1),  // reserved field in use
    };
    for (const Command& c : hostile) {
        ASSERT_TRUE(p.web.commands().try_push(c));
    }
    ASSERT_TRUE(p.web.commands().try_push(raw_command(10, 1, 3)));  // a good one among them

    sim.step(1, 0);
    EXPECT_EQ(sim.stats().commands_rejected, 6U);
    EXPECT_EQ(sim.stats().commands_applied, 1U);

    Status status{};
    ASSERT_TRUE(p.web.status().try_read(&status));
    EXPECT_EQ(status.mode, 3U) << "only the valid command changed anything";
    EXPECT_EQ(status.commands_rejected, 6U);
    EXPECT_EQ(status.commands_applied, 1U);
}

TEST(RtSimulatorStep, AFloodOfInvalidCommandsDoesNotLengthenACycle) {
    Pair p;
    RtSimulator sim(&p.rt, Config());
    for (int i = 0; i < 60; ++i) {
        ASSERT_TRUE(p.web.commands().try_push(raw_command(0, 99, 0)));
    }
    sim.step(1, 0);
    EXPECT_EQ(sim.stats().commands_rejected, kMaxCommandsPerCycle)
        << "rejected entries count against the same per-cycle bound as valid ones";
    sim.step(2, 0);
    EXPECT_EQ(sim.stats().commands_rejected, 2U * kMaxCommandsPerCycle);
}

// The rule that matters most for a real RT loop. Setting up (the region, the
// first cycles) may allocate; the cycles after that must not.
TEST(RtSimulatorStep, TheSteadyStateLoopAllocatesNothing) {
#ifdef WEBHMI_SANITIZED
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
#endif
    Pair p;
    RtSimulator sim(&p.rt, Config());
    for (std::uint64_t i = 0; i < 10; ++i) {
        sim.step(i, 0);
    }
    // Work for the loop to do, queued before counting starts.
    for (std::uint32_t i = 0; i < 40; ++i) {
        ASSERT_TRUE(p.web.commands().try_push(command_with_id(i + 1)));
    }
    p.web.setpoints().publish(Setpoints());

    std::size_t allocations = 0;
    {
        const AllocationScope scope;
        for (std::uint64_t i = 10; i < 5010; ++i) {
            sim.step(i, i % 7);
        }
        allocations = AllocationScope::count();
    }
    EXPECT_EQ(allocations, 0U) << "the loop allocated";
    EXPECT_EQ(sim.stats().cycles, 5010U);
    EXPECT_EQ(sim.stats().commands_applied, 40U) << "and it did real work while counted";
}

// The counter has to be able to see an allocation, or the test above proves
// nothing.
TEST(RtSimulatorStep, TheAllocationCounterDoesCountAllocations) {
#ifdef WEBHMI_SANITIZED
    GTEST_SKIP() << "operator new belongs to the sanitizer runtime in this build";
#endif
    std::size_t allocations = 0;
    {
        const AllocationScope scope;
        const std::string big(1000, 'x');  // a heap allocation
        allocations = AllocationScope::count();
        EXPECT_FALSE(big.empty());
    }
    EXPECT_GE(allocations, 1U);
}

TEST(RtSimulatorRun, KeepsToTheScheduleAndStopsWhenAsked) {
    Pair p;
    Config config;
    config.period_us = 1000;
    RtSimulator sim(&p.rt, config);
    std::atomic<bool> stop{false};

    std::thread loop([&] { sim.run(stop, 0); });
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    const auto asked = std::chrono::steady_clock::now();
    stop.store(true);
    loop.join();
    const auto stopped_after = std::chrono::steady_clock::now() - asked;

    EXPECT_LT(stopped_after, std::chrono::milliseconds(500)) << "it stops within about a period";
    EXPECT_GE(sim.stats().cycles, 5U) << "it ran";
    EXPECT_LE(sim.stats().cycles, 140U) << "and never faster than its schedule, catching up";
}

TEST(RtSimulatorRun, StopsByItselfAfterTheDuration) {
    Pair p;
    Config config;
    config.period_us = 500;
    RtSimulator sim(&p.rt, config);
    const std::atomic<bool> never{false};

    const auto start = std::chrono::steady_clock::now();
    sim.run(never, 60ULL * 1000000ULL);  // 60 ms
    const auto took = std::chrono::steady_clock::now() - start;

    EXPECT_GE(took, std::chrono::milliseconds(55));
    EXPECT_LT(took, std::chrono::milliseconds(2000));
    EXPECT_GE(sim.stats().cycles, 3U);
}

TEST(RtSimulatorRun, ReportsTheMinorFaultsOfTheRunAndHowMuchTheClockCosts) {
    Pair p;
    Config config;
    config.period_us = 500;
    RtSimulator sim(&p.rt, config);
    const std::atomic<bool> never{false};
    sim.run(never, 20ULL * 1000000ULL);
    EXPECT_LT(sim.stats().minor_faults, 100000U);
    EXPECT_GT(sim.stats().timer_overhead_ns, 0U) << "two clock reads take some time";
}

// What a region's first touch costs, and that prefault() removes it. Page
// faults are counted by the kernel for this process, so this is a measurement,
// not a model. It is run for each method, because they are different code and
// the touching one has already been wrong on one compiler: an atomic add of
// zero, which Clang turned into a plain load that left every first write to
// fault. Where faults cannot be observed (some sandboxes and emulators report
// none), there is nothing to compare and the test says so.
class SharedRegionPrefault : public ::testing::TestWithParam<SharedRegion::PrefaultMethod> {};

TEST_P(SharedRegionPrefault, RemovesMostOfThePageFaultsOfTheFirstPushes) {
    const auto faults = [] {
        struct rusage usage;
        ::getrusage(RUSAGE_SELF, &usage);
        return usage.ru_minflt;
    };
    const auto faults_of_4096_pushes = [&](bool prefault) {
        const std::string name = unique_name();
        CreateOptions options;
        options.layout.telemetry_slots = 4096;
        SharedRegion region;
        EXPECT_TRUE(SharedRegion::create(name.c_str(), options, &region).ok());
        if (prefault) {
            region.prefault(GetParam());
        }
        const long before = faults();
        TelemetryEvent e{};
        for (std::uint32_t i = 0; i < 4096; ++i) {
            e.sequence = i;
            region.telemetry().try_push(e);
        }
        return faults() - before;
    };

#ifdef WEBHMI_SANITIZED
    GTEST_SKIP() << "a sanitizer's shadow memory faults too, which is not the region's pages";
#endif
#ifdef WEBHMI_EMULATED
    GTEST_SKIP() << "under qemu-user the faults counted are the emulator's, and it answers "
                    "madvise(MADV_POPULATE_WRITE) without populating anything";
#endif
    const long without = faults_of_4096_pushes(false);
    const long with    = faults_of_4096_pushes(true);
    if (without < 8) {
        GTEST_SKIP() << "page faults are not observable here (" << without << " counted)";
    }
    // "Most", not "all": under a race detector the runtime's own shadow memory
    // faults too, and those are not the region's pages.
    EXPECT_LE(with * 2, without) << "with prefault: " << with << ", without: " << without;
}

INSTANTIATE_TEST_SUITE_P(Methods, SharedRegionPrefault,
                         ::testing::Values(SharedRegion::PrefaultMethod::kAuto,
                                           SharedRegion::PrefaultMethod::kTouch));

// prefault() writes to every page of a region that may be live, so what it must
// not do is change a byte of it. Page boundaries fall inside the slot array,
// and the first page starts with the header's magic: both are checked, with
// data whose first word is never zero, so a write of zero would show.
TEST(SharedRegionPrefaultData, ChangesNoDataAndIsSafeOnARegionInUse) {
    Pair p;
    constexpr std::uint32_t kEvents = 600;  // 600 slots of 24 bytes cross several pages
    for (std::uint32_t i = 0; i < kEvents; ++i) {
        TelemetryEvent e{};
        e.sequence     = i;
        e.timestamp_ns = 0x123456789ABCULL + i;
        e.value        = -static_cast<std::int64_t>(i) - 1;
        ASSERT_TRUE(p.rt.telemetry().try_push(e));
    }
    Status s{};
    s.cycle_count = 9;
    p.rt.status().publish(s);
    Setpoints sp{};
    sp.values[2] = 77;
    p.web.setpoints().publish(sp);

    // Both methods, on both mappings, repeatedly: neither may change a byte.
    p.rt.prefault(SharedRegion::PrefaultMethod::kTouch);
    p.web.prefault(SharedRegion::PrefaultMethod::kAuto);
    p.rt.prefault(SharedRegion::PrefaultMethod::kAuto);
    p.web.prefault(SharedRegion::PrefaultMethod::kTouch);

    EXPECT_EQ(p.rt.header().magic.load(), kMagic)
        << "the first word of the first page is the magic";
    Command probe{};
    probe.id = 5;
    ASSERT_TRUE(p.web.commands().try_push(probe)) << "channels still work after it";

    for (std::uint32_t i = 0; i < kEvents; ++i) {
        TelemetryEvent e{};
        ASSERT_TRUE(p.web.telemetry().try_pop(&e)) << "event " << i;
        EXPECT_EQ(e.sequence, i);
        EXPECT_EQ(e.timestamp_ns, 0x123456789ABCULL + i) << "event " << i;
        EXPECT_EQ(e.value, -static_cast<std::int64_t>(i) - 1) << "event " << i;
    }
    Status seen{};
    ASSERT_TRUE(p.web.status().try_read(&seen));
    EXPECT_EQ(seen.cycle_count, 9U);
    ASSERT_TRUE(p.rt.setpoints().update());
    EXPECT_EQ(p.rt.setpoints().latest().values[2], 77);

    // And a region attached afterwards still validates.
    SharedRegion again;
    EXPECT_TRUE(SharedRegion::attach(p.name.c_str(), &again).ok());

    SharedRegion empty;
    empty.prefault();  // nothing mapped: must do nothing, not crash
}

TEST(RtSimulatorSetup, RefusesValuesThatCannotBeRight) {
    EXPECT_FALSE(set_fifo_priority(0));
    EXPECT_EQ(errno, EINVAL);
    EXPECT_FALSE(set_fifo_priority(100));
    EXPECT_FALSE(set_fifo_priority(-1));
    EXPECT_FALSE(pin_to_cpu(-1));
    EXPECT_EQ(errno, EINVAL);
    EXPECT_FALSE(pin_to_cpu(CPU_SETSIZE));
}

TEST(RtSimulatorReport, SaysWhatHappenedAndWhatItCost) {
    Pair p;
    const Config config;
    RtSimulator sim(&p.rt, config);
    for (std::uint64_t i = 0; i < 50; ++i) {
        sim.step(i, 0);
    }

    std::FILE* out = std::tmpfile();
    ASSERT_NE(out, nullptr);
    print_report(out, config, sim.stats(), p.rt.telemetry().high_water(),
                 p.rt.telemetry().capacity());
    ASSERT_EQ(std::fseek(out, 0, SEEK_SET), 0);
    std::string text;
    char buffer[256];
    while (std::fgets(buffer, sizeof(buffer), out) != nullptr) {
        text += buffer;
    }
    EXPECT_EQ(std::fclose(out), 0);

    EXPECT_NE(text.find("50 cycles"), std::string::npos) << text;
    EXPECT_NE(text.find("50 pushed, 0 rejected"), std::string::npos) << text;
    EXPECT_NE(text.find("high-water 50 of 1024"), std::string::npos) << text;
    EXPECT_NE(text.find("telemetry push"), std::string::npos) << text;
    EXPECT_NE(text.find("status publish"), std::string::npos) << text;
    EXPECT_NE(text.find("minor page faults"), std::string::npos) << text;
}

// Two real processes: the simulator runs as the RT side in a child, and this
// process is the web side. It must see a live status, telemetry in order, and a
// command it sends taken and counted.
TEST(RtSimulatorProcesses, AWebProcessSeesAndCommandsASimulatorInAnother) {
    const std::string name = unique_name();
    // The child leaves with _exit(), which runs no destructors, so the region it
    // created is never unlinked by it. Whatever happens in this test, the name
    // goes.
    struct RemoveName {
        const std::string& name;
        ~RemoveName() { SharedRegion::unlink(name.c_str()); }
    } const cleanup{name};

    const auto pid = ::fork();
    if (pid == 0) {
        SharedRegion region;
        CreateOptions options;
        options.on_existing = ExistingPolicy::kAdopt;
        if (!SharedRegion::create(name.c_str(), options, &region).ok()) {
            ::_exit(40);
        }
        region.prefault();
        Config config;
        config.period_us = 1000;
        RtSimulator sim(&region, config);
        const std::atomic<bool> never{false};
        sim.run(never, 1500ULL * 1000000ULL);
        ::_exit(0);
    }
    ASSERT_GT(pid, 0);

    SharedRegion web;
    const OpenResult attached = SharedRegion::attach(name.c_str(), &web, 5000);
    ASSERT_TRUE(attached.ok()) << to_string(attached.status) << ", errno " << attached.error_number
                               << ", header " << static_cast<int>(attached.header_status);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    const auto waiting  = [&](auto condition) {
        while (!condition()) {
            if (std::chrono::steady_clock::now() > deadline) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return true;
    };

    // The status moves on by itself.
    Status first{};
    ASSERT_TRUE(waiting([&] { return web.status().try_read(&first) && first.cycle_count >= 5; }));
    Status later{};
    ASSERT_TRUE(waiting([&] {
        return web.status().try_read(&later) && later.cycle_count > first.cycle_count + 5;
    }));

    // A command sent from here is taken by the other process, and says so.
    for (std::uint32_t id = 1; id <= 3; ++id) {
        ASSERT_TRUE(web.commands().try_push(command_with_id(id)));
    }
    Status after{};
    EXPECT_TRUE(waiting([&] {
        return web.status().try_read(&after) && after.commands_applied == 3;
    })) << "applied: "
        << after.commands_applied;

    // Telemetry arrives in order, without duplicates, whatever was dropped.
    TelemetryEvent e{};
    bool have_previous     = false;
    std::uint32_t previous = 0;
    std::uint32_t received = 0;
    bool in_order          = true;
    while (web.telemetry().try_pop(&e)) {
        in_order      = in_order && (!have_previous || e.sequence > previous);
        previous      = e.sequence;
        have_previous = true;
        ++received;
    }
    EXPECT_GT(received, 0U);
    EXPECT_TRUE(in_order);

    int wstatus = 0;
    ASSERT_EQ(::waitpid(pid, &wstatus, 0), pid);
    EXPECT_TRUE(exited_with(wstatus, 0)) << "wait status " << wstatus;
}
