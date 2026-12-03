// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/api/shm_bridge_reader.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/bridge/command_channel.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/shm_region.h"

using namespace webhmi::api;     // NOLINT(google-build-using-namespace)
using namespace webhmi::bridge;  // NOLINT(google-build-using-namespace)

namespace {

constexpr std::uint64_t kMs     = 1000000ULL;
constexpr std::uint64_t kSecond = 1000 * kMs;

std::string unique_name() {
    static std::atomic<int> counter{0};
    return "/webhmi-reader-" + std::to_string(::getpid()) + "-" + std::to_string(counter++);
}

// A status whose every field is derived from `cycle`, so a torn or mixed read
// shows.
Status status_of(std::uint64_t cycle, std::uint64_t timestamp_ns) {
    Status s{};
    s.timestamp_ns      = timestamp_ns;
    s.cycle_count       = cycle;
    s.worst_lateness_ns = cycle * 3;
    s.mode              = static_cast<std::uint32_t>(cycle % 4);
    s.flags             = static_cast<std::uint32_t>(cycle * 7);
    s.commands_applied  = static_cast<std::uint32_t>(cycle * 2);
    s.commands_rejected = static_cast<std::uint32_t>(cycle + 1);
    return s;
}

bool consistent(const Status& s) {
    const Status e = status_of(s.cycle_count, s.timestamp_ns);
    return s.worst_lateness_ns == e.worst_lateness_ns && s.mode == e.mode && s.flags == e.flags &&
           s.commands_applied == e.commands_applied && s.commands_rejected == e.commands_rejected;
}

// Overwrites the sequence counter of the status seqlock directly in the shared
// memory, as a writer that died mid-write would have left it.
void set_status_sequence(const std::string& name, std::uint32_t value) {
    const int fd = ::shm_open(name.c_str(), O_RDWR, 0);
    ASSERT_GE(fd, 0);
    struct stat st;
    ASSERT_EQ(::fstat(fd, &st), 0);
    void* base = ::mmap(nullptr, static_cast<std::size_t>(st.st_size), PROT_READ | PROT_WRITE,
                        MAP_SHARED, fd, 0);
    ::close(fd);
    ASSERT_NE(base, MAP_FAILED);
    const auto* header = static_cast<const RegionHeader*>(base);
    auto* control      = reinterpret_cast<SeqlockControl*>(
        static_cast<unsigned char*>(base) +
        header->channels[static_cast<std::size_t>(Channel::kStatus)].offset);
    control->sequence.store(value);
    ::munmap(base, static_cast<std::size_t>(st.st_size));
}

class ShmBridgeReaderTest : public ::testing::Test {
protected:
    ShmBridgeReaderTest() : name_(unique_name()) {}

    ShmBridgeReader make_reader(std::uint64_t retry_ms = 500, std::uint64_t reattach_ms = 2000) {
        ShmBridgeReader::Options o;
        o.region_name       = name_;
        o.retry_interval_ms = retry_ms;
        o.reattach_after_ms = reattach_ms;
        return ShmBridgeReader(o, [this] { return now_; });
    }

    bool create_rt_region(SharedRegion* region, std::uint32_t telemetry_slots = 8,
                          std::uint32_t command_slots = kDefaultCommandSlots) {
        CreateOptions options;
        options.layout.telemetry_slots = telemetry_slots;
        options.layout.command_slots   = command_slots;
        return SharedRegion::create(name_.c_str(), options, region).ok();
    }

    std::string name_;
    std::uint64_t now_ = 100 * kSecond;
};

}  // namespace

TEST_F(ShmBridgeReaderTest, WithNoRegionItIsNotConnectedAndSaysSo) {
    ShmBridgeReader reader = make_reader();
    const auto s           = reader.read();
    EXPECT_FALSE(s.connected);
    EXPECT_FALSE(s.has_status);
    EXPECT_EQ(s.read_at_ns, now_);
}

TEST_F(ShmBridgeReaderTest, ReportsTheStatusTheRtSidePublished) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    rt.status().publish(status_of(77, now_ - 5 * kMs));

    ShmBridgeReader reader = make_reader();
    const auto s           = reader.read();
    ASSERT_TRUE(s.connected);
    ASSERT_TRUE(s.has_status);
    EXPECT_EQ(s.status.cycle_count, 77U);
    EXPECT_EQ(s.status.timestamp_ns, now_ - 5 * kMs);
    EXPECT_TRUE(consistent(s.status));
}

TEST_F(ShmBridgeReaderTest, ARegionNothingHasBeenPublishedToIsConnectedButHasNoStatus) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    ShmBridgeReader reader = make_reader();
    const auto s           = reader.read();
    EXPECT_TRUE(s.connected);
    EXPECT_FALSE(s.has_status) << "the zeroes it was created with are not a status";
    EXPECT_EQ(s.telemetry.capacity, 8U);
}

TEST_F(ShmBridgeReaderTest, ReportsTheTelemetryRingFromTheConsumersSide) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt, 8));
    for (std::uint32_t i = 0; i < 12; ++i) {  // 8 fit, 4 are dropped
        TelemetryEvent e{};
        e.sequence = i;
        rt.telemetry().try_push(e);
    }
    ShmBridgeReader reader = make_reader();
    const auto s           = reader.read();
    EXPECT_EQ(s.telemetry.capacity, 8U);
    EXPECT_EQ(s.telemetry.queued, 8U);
    EXPECT_EQ(s.telemetry.dropped, 4U);
    EXPECT_EQ(s.telemetry.high_water, 8U);
}

TEST_F(ShmBridgeReaderTest, DrainingTakesTheEventsOffTheRingOldestFirstAndFreesItsRoom) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt, 8));
    for (std::uint32_t i = 0; i < 6; ++i) {
        TelemetryEvent e{};
        e.sequence     = i;
        e.value        = 100 + i;
        e.signal_id    = static_cast<std::uint16_t>(i % 2);
        e.timestamp_ns = 1000 + i;
        ASSERT_TRUE(rt.telemetry().try_push(e));
    }
    ShmBridgeReader reader = make_reader();
    ASSERT_TRUE(reader.read().connected) << "attaches on a read, which is what drives it";

    TelemetryEvent got[4] = {};
    ASSERT_EQ(reader.drain_telemetry(got, 4), 4U) << "no more than asked for";
    for (std::uint32_t i = 0; i < 4; ++i) {
        EXPECT_EQ(got[i].sequence, i) << "oldest first";
        EXPECT_EQ(got[i].value, static_cast<std::int64_t>(100 + i));
        EXPECT_EQ(got[i].timestamp_ns, 1000U + i);
    }
    EXPECT_EQ(reader.read().telemetry.queued, 2U);
    ASSERT_EQ(reader.drain_telemetry(got, 4), 2U) << "what is left";
    EXPECT_EQ(got[0].sequence, 4U);
    EXPECT_EQ(got[1].sequence, 5U);
    EXPECT_EQ(reader.drain_telemetry(got, 4), 0U) << "and then nothing";

    // The room is the RT side's again: the ring that was full takes new events.
    for (std::uint32_t i = 0; i < 8; ++i) {
        EXPECT_TRUE(rt.telemetry().try_push(TelemetryEvent{})) << i;
    }
    EXPECT_EQ(reader.read().telemetry.dropped, 0U);
}

TEST_F(ShmBridgeReaderTest, DrainingWithNoRegionOrNothingQueuedTakesNothingAndDoesNotLookForOne) {
    ShmBridgeReader reader = make_reader();
    TelemetryEvent got[2]  = {};
    EXPECT_EQ(reader.drain_telemetry(got, 2), 0U) << "no region yet";

    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    EXPECT_EQ(reader.drain_telemetry(got, 2), 0U)
        << "the region exists but only read() attaches to it, as it is the one that retries";
    ASSERT_TRUE(reader.read().connected);
    EXPECT_EQ(reader.drain_telemetry(got, 2), 0U) << "attached, and nothing queued";
    EXPECT_EQ(reader.drain_telemetry(got, 0), 0U) << "and asking for none takes none";
}

TEST_F(ShmBridgeReaderTest, DrainingFollowsARestartedRtSideToItsNewRing) {
    SharedRegion first;
    ASSERT_TRUE(create_rt_region(&first));
    first.status().publish(status_of(1, now_));
    TelemetryEvent e{};
    e.sequence = 1;
    ASSERT_TRUE(first.telemetry().try_push(e));
    ShmBridgeReader reader = make_reader(500, 2000);
    ASSERT_TRUE(reader.read().has_status);
    TelemetryEvent got[2] = {};
    ASSERT_EQ(reader.drain_telemetry(got, 2), 1U);

    // The RT side restarts with a region of its own, and the reader finds it as it does for the
    // status.
    first = SharedRegion();
    SharedRegion::unlink(name_.c_str());
    SharedRegion second;
    ASSERT_TRUE(create_rt_region(&second));
    second.status().publish(status_of(1, now_ + 10 * kSecond));
    e.sequence = 77;
    ASSERT_TRUE(second.telemetry().try_push(e));
    now_ += 10 * kSecond;
    ASSERT_TRUE(reader.read().has_status);
    ASSERT_EQ(reader.drain_telemetry(got, 2), 1U);
    EXPECT_EQ(got[0].sequence, 77U) << "from the new ring";
}

TEST_F(ShmBridgeReaderTest, FindsTheRegionWhenItAppearsButNotMoreOftenThanTheRetryInterval) {
    ShmBridgeReader reader = make_reader(500);
    EXPECT_FALSE(reader.read().connected);  // first attempt, finds nothing

    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    rt.status().publish(status_of(1, now_));

    now_ += 100 * kMs;
    EXPECT_FALSE(reader.read().connected) << "100 ms later: inside the retry interval";
    now_ += 399 * kMs;
    EXPECT_FALSE(reader.read().connected) << "499 ms after the attempt: still inside it";
    now_ += 1 * kMs;
    const auto s = reader.read();
    EXPECT_TRUE(s.connected) << "500 ms after it: tried again, and found it";
    EXPECT_TRUE(s.has_status);
}

TEST_F(ShmBridgeReaderTest, ARunningRtSideIsNotReattachedToNeedlessly) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    ShmBridgeReader reader = make_reader(500, 2000);

    // The RT side publishes every 10 ms of the fake clock. The reader reads far
    // more often than the retry interval and must stay on the same mapping: the
    // proof is that it keeps seeing what is published, without a gap.
    for (std::uint64_t cycle = 1; cycle <= 300; ++cycle) {
        now_ += 10 * kMs;
        rt.status().publish(status_of(cycle, now_));
        const auto s = reader.read();
        ASSERT_TRUE(s.connected) << cycle;
        ASSERT_TRUE(s.has_status) << cycle;
        ASSERT_EQ(s.status.cycle_count, cycle);
    }
}

TEST_F(ShmBridgeReaderTest, AQuietRtSideKeepsItsLastStatusVisibleForTheApiToFlagAsStale) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    rt.status().publish(status_of(9, now_));
    ShmBridgeReader reader = make_reader();
    ASSERT_TRUE(reader.read().has_status);

    now_ += 60 * kSecond;  // the RT side says nothing for a minute
    const auto s = reader.read();
    EXPECT_TRUE(s.connected);
    ASSERT_TRUE(s.has_status);
    EXPECT_EQ(s.status.cycle_count, 9U) << "the last known value is still reported";
    EXPECT_EQ(s.read_at_ns - s.status.timestamp_ns, 60 * kSecond) << "so that its age can be told";
}

// An RT process that restarts by creating a region anew leaves the web side
// mapped to a file nobody writes any more. The reader must find the new one.
TEST_F(ShmBridgeReaderTest, FindsTheNewRegionOfARestartedRtSide) {
    ShmBridgeReader reader = make_reader(500, 2000);
    {
        SharedRegion old_rt;
        ASSERT_TRUE(create_rt_region(&old_rt));
        old_rt.status().publish(status_of(100, now_));
        const auto s = reader.read();
        ASSERT_TRUE(s.has_status);
        ASSERT_EQ(s.status.cycle_count, 100U);
    }  // the old RT process dies; its region's name goes with it

    SharedRegion new_rt;
    ASSERT_TRUE(create_rt_region(&new_rt));

    now_ += 3 * kSecond;  // the old status is now older than reattach_after_ms
    new_rt.status().publish(status_of(1, now_));
    const auto s = reader.read();
    ASSERT_TRUE(s.connected);
    ASSERT_TRUE(s.has_status);
    EXPECT_EQ(s.status.cycle_count, 1U) << "it moved to the new region";
}

TEST_F(ShmBridgeReaderTest, WhenTheRtSideIsGoneForGoodItReportsTheLastStatusAndKeepsLooking) {
    ShmBridgeReader reader = make_reader(500, 2000);
    {
        SharedRegion rt;
        ASSERT_TRUE(create_rt_region(&rt));
        rt.status().publish(status_of(5, now_));
        ASSERT_TRUE(reader.read().has_status);
    }
    for (int i = 0; i < 5; ++i) {
        now_ += 3 * kSecond;
        const auto s = reader.read();
        EXPECT_TRUE(s.connected) << "its mapping still stands";
        EXPECT_TRUE(s.has_status);
        EXPECT_EQ(s.status.cycle_count, 5U);
    }
}

// A writer that died halfway through publishing leaves the sequence odd, and a
// reader that waited for it would hold an HTTP worker for ever.
TEST_F(ShmBridgeReaderTest, AWriterStuckMidWriteCostsABoundedReadNotAHungWorker) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    rt.status().publish(status_of(3, now_));
    ShmBridgeReader reader = make_reader();
    ASSERT_TRUE(reader.read().has_status);

    set_status_sequence(name_, 7);  // odd: "a write is in progress"
    const auto begin = std::chrono::steady_clock::now();
    const auto s     = reader.read();
    const auto took  = std::chrono::steady_clock::now() - begin;
    EXPECT_TRUE(s.connected);
    EXPECT_FALSE(s.has_status) << "no consistent status could be read";
    EXPECT_LT(took, std::chrono::seconds(1)) << "it gave up instead of waiting";

    rt.status().publish(status_of(4, now_));  // the writer comes back and repairs it
    const auto repaired = reader.read();
    ASSERT_TRUE(repaired.has_status);
    EXPECT_EQ(repaired.status.cycle_count, 4U);
}

TEST_F(ShmBridgeReaderTest, ABadRegionNameJustMeansNotConnected) {
    ShmBridgeReader::Options o;
    o.region_name = "no-slash";
    ShmBridgeReader reader(o);
    const auto s = reader.read();
    EXPECT_FALSE(s.connected);
}

TEST_F(ShmBridgeReaderTest, WorksWithTheRealClockAndManyThreadsWhileTheRtSidePublishes) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    rt.status().publish(status_of(1, 1));

    ShmBridgeReader::Options o;
    o.region_name = name_;
    ShmBridgeReader reader(o);  // the default clock

    std::atomic<bool> stop{false};
    std::atomic<int> torn{0};
    std::atomic<int> reads{0};
    std::vector<std::thread> readers;
    readers.reserve(4);
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&] {
            while (!stop.load()) {
                const auto s = reader.read();
                if (s.has_status && !consistent(s.status)) {
                    ++torn;
                }
                ++reads;
            }
        });
    }
    constexpr std::uint64_t kLastCycle = 20000;
    for (std::uint64_t cycle = 2; cycle < kLastCycle; ++cycle) {
        rt.status().publish(status_of(cycle, cycle));
    }
    // The writer is much faster than the threads are started, and on a machine that
    // is busy (a CI runner, one CPU) it can finish before any reader has run: then
    // nothing was concurrent and the test says nothing. So it goes on, with the last
    // value, until each reader has read, or until it is clear one never will.
    constexpr int kEnoughReads = 400;
    const auto deadline        = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (reads.load() < kEnoughReads && std::chrono::steady_clock::now() < deadline) {
        rt.status().publish(status_of(kLastCycle, kLastCycle));
        std::this_thread::yield();
    }
    stop.store(true);
    for (auto& r : readers) {
        r.join();
    }
    EXPECT_EQ(torn.load(), 0) << "a status mixing two publishes reached the API";
    EXPECT_GE(reads.load(), kEnoughReads) << "the readers never got to run";
}

// ---- commands (IBridgeCommander)

TEST_F(ShmBridgeReaderTest, WithNoRegionACommandIsNotQueuedAnywhere) {
    ShmBridgeReader reader       = make_reader();
    const CommandReceipt receipt = reader.send(CommandType::kNop, 0);
    EXPECT_EQ(receipt.outcome, CommandOutcome::kRtUnavailable);
    EXPECT_EQ(receipt.id, 0U);
}

TEST_F(ShmBridgeReaderTest, ACommandReachesTheRtSideIntactAndInOrder) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    ShmBridgeReader reader = make_reader();
    ASSERT_TRUE(reader.read().connected);

    const CommandReceipt a = reader.send(CommandType::kSetMode, 2);
    const CommandReceipt b = reader.send(CommandType::kResetCounters, 0);
    ASSERT_EQ(a.outcome, CommandOutcome::kQueued);
    ASSERT_EQ(b.outcome, CommandOutcome::kQueued);
    EXPECT_EQ(a.id, 1U);
    EXPECT_EQ(b.id, 2U);

    CommandReceiver receiver(&rt.commands());
    Command got{};
    ASSERT_EQ(receiver.poll(&got), PollResult::kCommand);
    EXPECT_EQ(got.id, 1U);
    EXPECT_EQ(got.type, static_cast<std::uint16_t>(CommandType::kSetMode));
    EXPECT_EQ(got.argument, 2);
    ASSERT_EQ(receiver.poll(&got), PollResult::kCommand);
    EXPECT_EQ(got.id, 2U);
    EXPECT_EQ(got.type, static_cast<std::uint16_t>(CommandType::kResetCounters));
    EXPECT_EQ(receiver.poll(&got), PollResult::kEmpty);
}

TEST_F(ShmBridgeReaderTest, ACommandTheContractRefusesIsNeverQueued) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt));
    ShmBridgeReader reader = make_reader();
    ASSERT_TRUE(reader.read().connected);

    EXPECT_EQ(reader.send(CommandType::kSetMode, kMaxMode + 1).outcome, CommandOutcome::kInvalid);
    EXPECT_EQ(reader.send(CommandType::kNop, 5).outcome, CommandOutcome::kInvalid);
    CommandReceiver receiver(&rt.commands());
    Command got{};
    EXPECT_EQ(receiver.poll(&got), PollResult::kEmpty);
}

TEST_F(ShmBridgeReaderTest, AFullRingSaysSoAndRoomFreedByTheRtSideIsUsedAgain) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt, 8, 4));
    ShmBridgeReader reader = make_reader();
    ASSERT_TRUE(reader.read().connected);

    int queued = 0;
    CommandReceipt last;
    for (int i = 0; i < 64; ++i) {
        last = reader.send(CommandType::kNop, 0);
        if (last.outcome != CommandOutcome::kQueued) {
            break;
        }
        ++queued;
    }
    EXPECT_GT(queued, 0);
    EXPECT_LT(queued, 64) << "the ring has a size";
    EXPECT_EQ(last.outcome, CommandOutcome::kQueueFull);

    CommandReceiver receiver(&rt.commands());
    Command got{};
    ASSERT_EQ(receiver.poll(&got), PollResult::kCommand);
    EXPECT_EQ(reader.send(CommandType::kNop, 0).outcome, CommandOutcome::kQueued);
}

// A restarted RT side is a new region and a new ring. The commands that follow go to it, and their
// ids keep going up: the id of a command is what the audit and the RT side's log say it was.
TEST_F(ShmBridgeReaderTest, AfterTheRtSideRestartsCommandsGoToItsNewRingWithIdsThatContinue) {
    ShmBridgeReader reader = make_reader(500, 2000);
    {
        SharedRegion old_rt;
        ASSERT_TRUE(create_rt_region(&old_rt));
        old_rt.status().publish(status_of(100, now_));
        ASSERT_TRUE(reader.read().has_status);
        ASSERT_EQ(reader.send(CommandType::kNop, 0).id, 1U);
        ASSERT_EQ(reader.send(CommandType::kNop, 0).id, 2U);
    }

    SharedRegion new_rt;
    ASSERT_TRUE(create_rt_region(&new_rt));
    now_ += 3 * kSecond;
    new_rt.status().publish(status_of(1, now_));
    ASSERT_TRUE(reader.read().has_status);  // moves to the new region

    const CommandReceipt receipt = reader.send(CommandType::kSetMode, 3);
    ASSERT_EQ(receipt.outcome, CommandOutcome::kQueued);
    EXPECT_EQ(receipt.id, 3U);
    CommandReceiver receiver(&new_rt.commands());
    Command got{};
    ASSERT_EQ(receiver.poll(&got), PollResult::kCommand);
    EXPECT_EQ(got.id, 3U);
    EXPECT_EQ(got.argument, 3);
}

// Several worker threads may send at once: the ring has one producer, so the reader serialises
// them, and every id is used once and every command arrives.
TEST_F(ShmBridgeReaderTest, CommandsFromManyThreadsAreEachQueuedOnceWithADistinctId) {
    SharedRegion rt;
    ASSERT_TRUE(create_rt_region(&rt, 8, 1024));
    ShmBridgeReader::Options o;
    o.region_name = name_;
    ShmBridgeReader reader(o);
    ASSERT_TRUE(reader.read().connected);

    constexpr int kThreads = 4;
    constexpr int kEach    = 200;
    std::atomic<int> queued{0};
    std::vector<std::thread> senders;
    senders.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        senders.emplace_back([&] {
            for (int i = 0; i < kEach; ++i) {
                if (reader.send(CommandType::kNop, 0).outcome == CommandOutcome::kQueued) {
                    ++queued;
                }
            }
        });
    }
    for (auto& t : senders) {
        t.join();
    }
    EXPECT_EQ(queued.load(), kThreads * kEach);

    CommandReceiver receiver(&rt.commands());
    Command got{};
    std::vector<bool> seen(kThreads * kEach + 1, false);
    std::uint32_t previous = 0;
    int taken              = 0;
    while (receiver.poll(&got) == PollResult::kCommand) {
        ASSERT_LE(got.id, static_cast<std::uint32_t>(kThreads * kEach));
        EXPECT_FALSE(seen[got.id]) << "id " << got.id << " twice";
        seen[got.id] = true;
        EXPECT_GT(got.id, previous) << "ids reach the ring in the order they were given";
        previous = got.id;
        ++taken;
    }
    EXPECT_EQ(taken, kThreads * kEach);
}
