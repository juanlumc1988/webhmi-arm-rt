// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/bridge/seqlock.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <thread>

#include <gtest/gtest.h>

#include "aligned_memory.h"
#include "webhmi/bridge/contract.h"

using namespace webhmi::bridge;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::AlignedMemory;

namespace {

using Snapshot = Seqlock<Status>;

// A value that checks itself: every field is derived from `n`, so a copy
// assembled from two different values cannot pass.
Status make_status(std::uint64_t n) {
    Status s;
    s.timestamp_ns      = n * 7U + 3U;
    s.cycle_count       = n;
    s.worst_lateness_ns = ~n;
    s.mode              = static_cast<std::uint32_t>(n);
    s.flags             = static_cast<std::uint32_t>(n * 2654435761U);
    s.commands_applied  = static_cast<std::uint32_t>(n * 3U);
    s.commands_rejected = static_cast<std::uint32_t>(~n);
    return s;
}

bool is_consistent(const Status& s) {
    const Status expected = make_status(s.cycle_count);
    return std::memcmp(&s, &expected, sizeof(s)) == 0;
}

// Before the first publish the payload is all zeros. That is a legitimate value
// to read, and not make_status(0), so it has to be accepted explicitly: a
// reader that starts before the writer will see it.
bool is_initial_value(const Status& s) {
    Status zero;
    std::memset(&zero, 0, sizeof(zero));
    return std::memcmp(&s, &zero, sizeof(s)) == 0;
}

struct SnapshotFixture {
    SnapshotFixture() : memory(static_cast<std::size_t>(Snapshot::bytes_for())) {
        EXPECT_TRUE(Snapshot::create(memory.get(), memory.size(), &writer));
        EXPECT_TRUE(Snapshot::attach(memory.get(), memory.size(), &reader));
    }
    AlignedMemory memory;
    Snapshot writer;
    Snapshot reader;
};

}  // namespace

TEST(SeqlockSetup, RejectsBadArguments) {
    AlignedMemory memory(static_cast<std::size_t>(Snapshot::bytes_for()) + 64);
    Snapshot view;

    EXPECT_FALSE(Snapshot::create(nullptr, memory.size(), &view));
    EXPECT_FALSE(Snapshot::create(memory.get(), memory.size(), nullptr));
    EXPECT_FALSE(
        Snapshot::create(static_cast<unsigned char*>(memory.get()) + 8, memory.size() - 8, &view))
        << "misaligned";
    EXPECT_FALSE(
        Snapshot::create(memory.get(), static_cast<std::size_t>(Snapshot::bytes_for()) - 1, &view))
        << "one byte short";
    EXPECT_FALSE(Snapshot::attach(nullptr, memory.size(), &view));
    EXPECT_FALSE(Snapshot::attach(memory.get(), 8, &view));
    EXPECT_FALSE(view.valid()) << "a failed call leaves the view untouched";

    EXPECT_TRUE(
        Snapshot::create(memory.get(), static_cast<std::size_t>(Snapshot::bytes_for()), &view));
    EXPECT_TRUE(view.valid());
}

TEST(Seqlock, ReadsZerosBeforeTheFirstPublish) {
    const SnapshotFixture f;
    Status out = make_status(99);
    ASSERT_TRUE(f.reader.try_read(&out));

    Status zero;
    std::memset(&zero, 0, sizeof(zero));
    EXPECT_EQ(std::memcmp(&out, &zero, sizeof(out)), 0);
    EXPECT_EQ(f.reader.publish_count(), 0U);
}

TEST(Seqlock, ReadsTheLatestPublishedValue) {
    SnapshotFixture f;
    Status out;
    for (std::uint64_t n = 1; n <= 5; ++n) {
        f.writer.publish(make_status(n));
        ASSERT_TRUE(f.reader.try_read(&out));
        EXPECT_EQ(out.cycle_count, n);
        EXPECT_TRUE(is_consistent(out));
    }
    EXPECT_EQ(f.reader.publish_count(), 5U);

    // Reading does not consume: the same value again.
    ASSERT_TRUE(f.reader.try_read(&out));
    EXPECT_EQ(out.cycle_count, 5U);
}

TEST(Seqlock, CounterIsEvenWhenStableAndAdvancesByTwoPerPublish) {
    SnapshotFixture f;
    auto* ctrl = f.memory.as<SeqlockControl>();
    for (std::uint32_t n = 0; n < 10; ++n) {
        EXPECT_EQ(ctrl->sequence.load(), n * 2U);
        f.writer.publish(make_status(n));
    }
}

TEST(Seqlock, ReaderGivesUpWhileAWriteIsInProgressAndLeavesOutputUntouched) {
    SnapshotFixture f;
    f.writer.publish(make_status(1));
    f.memory.as<SeqlockControl>()->sequence.store(3);  // odd: a write is in progress

    Status out = make_status(42);
    EXPECT_FALSE(f.reader.try_read(&out, 10));
    EXPECT_EQ(out.cycle_count, 42U) << "a failed read must not write the output";
    EXPECT_FALSE(f.reader.try_read(&out, 0)) << "zero attempts means no read";
}

// A writer that died between the two counter updates leaves it odd. The next
// publish must repair that, not make it worse (odd + 1 would look stable but
// carry a half-written value).
TEST(Seqlock, ARestartedWriterRepairsACounterLeftOddByACrash) {
    SnapshotFixture f;
    f.writer.publish(make_status(1));
    auto* ctrl = f.memory.as<SeqlockControl>();
    ctrl->sequence.store(5);  // died mid-write

    Snapshot restarted;
    ASSERT_TRUE(Snapshot::attach(f.memory.get(), f.memory.size(), &restarted));
    restarted.publish(make_status(7));

    EXPECT_EQ(ctrl->sequence.load() % 2U, 0U) << "stable again";
    Status out;
    ASSERT_TRUE(f.reader.try_read(&out));
    EXPECT_EQ(out.cycle_count, 7U);
    EXPECT_TRUE(is_consistent(out));
}

TEST(Seqlock, EveryReaderViewSeesTheSameValue) {
    SnapshotFixture f;
    Snapshot second;
    ASSERT_TRUE(Snapshot::attach(f.memory.get(), f.memory.size(), &second));
    f.writer.publish(make_status(11));

    Status a;
    Status b;
    ASSERT_TRUE(f.reader.try_read(&a));
    ASSERT_TRUE(second.try_read(&b));
    EXPECT_EQ(std::memcmp(&a, &b, sizeof(a)), 0);
}

// One writer publishing as fast as it can, two readers reading as fast as they
// can. Whatever a reader gets must be one whole value, and values must never go
// backwards for the same reader.
TEST(SeqlockConcurrent, ReadersNeverSeeATornValueOrTimeGoBackwards) {
    constexpr std::uint64_t kPublishes = 300000;
    SnapshotFixture f;

    std::atomic<bool> done{false};
    struct Result {
        std::uint64_t reads     = 0;
        std::uint64_t torn      = 0;
        std::uint64_t regressed = 0;
        std::uint64_t gave_up   = 0;
        std::uint64_t last      = 0;
    };
    Result results[2];
    // How far each reader has got, for the writer to see.
    std::atomic<std::uint64_t> progress[2] = {{0}, {0}};
    constexpr std::uint64_t kEnoughReads   = 200;

    std::thread writer([&] {
        for (std::uint64_t n = 1; n <= kPublishes; ++n) {
            f.writer.publish(make_status(n));
        }
        // Publishing is much faster than starting a thread, and on a busy machine (a
        // CI runner, one CPU) the writer can be done before a reader has run: then
        // nothing was concurrent and the test says nothing. So the writer goes on with
        // the last value until both readers have read, or it is clear one never will.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while ((progress[0].load() < kEnoughReads || progress[1].load() < kEnoughReads) &&
               std::chrono::steady_clock::now() < deadline) {
            f.writer.publish(make_status(kPublishes));
            std::this_thread::yield();
        }
        done.store(true, std::memory_order_release);
    });

    const auto read_loop = [&](Result& r, std::atomic<std::uint64_t>& seen) {
        Snapshot view;
        ASSERT_TRUE(Snapshot::attach(f.memory.get(), f.memory.size(), &view));
        Status s;
        while (!done.load(std::memory_order_acquire)) {
            if (!view.try_read(&s, 100)) {
                ++r.gave_up;
                continue;
            }
            ++r.reads;
            seen.store(r.reads);
            if (!is_initial_value(s) && !is_consistent(s)) {
                ++r.torn;
            }
            if (s.cycle_count < r.last) {
                ++r.regressed;
            }
            r.last = s.cycle_count;
        }
    };
    std::thread reader_a(read_loop, std::ref(results[0]), std::ref(progress[0]));
    std::thread reader_b(read_loop, std::ref(results[1]), std::ref(progress[1]));
    writer.join();
    reader_a.join();
    reader_b.join();

    for (const Result& r : results) {
        EXPECT_EQ(r.torn, 0U) << "a read mixed two values";
        EXPECT_EQ(r.regressed, 0U) << "a reader saw an older value after a newer one";
        EXPECT_GE(r.reads, kEnoughReads) << "a reader never got to run";
    }
    Status last;
    ASSERT_TRUE(f.reader.try_read(&last));
    EXPECT_EQ(last.cycle_count, kPublishes);
}
