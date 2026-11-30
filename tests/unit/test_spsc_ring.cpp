// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/bridge/spsc_ring.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <new>
#include <random>
#include <thread>

#include <gtest/gtest.h>

#include "webhmi/bridge/contract.h"

using namespace webhmi::bridge;  // NOLINT(google-build-using-namespace)

namespace {

// Memory aligned to a cache line, and filled with a pattern rather than zeros:
// create() must not depend on the memory it is given being clean.
class AlignedMemory {
public:
    explicit AlignedMemory(std::size_t bytes)
        : bytes_(bytes), memory_(::operator new(bytes, std::align_val_t{kCacheLine})) {
        std::memset(memory_, 0xA5, bytes_);
    }
    ~AlignedMemory() { ::operator delete(memory_, std::align_val_t{kCacheLine}); }
    AlignedMemory(const AlignedMemory&)            = delete;
    AlignedMemory& operator=(const AlignedMemory&) = delete;

    void* get() { return memory_; }
    std::size_t size() const { return bytes_; }
    RingControl* control() { return static_cast<RingControl*>(memory_); }

private:
    std::size_t bytes_;
    void* memory_;
};

using Ring = SpscRing<std::uint64_t>;

std::size_t ring_size_bytes(std::uint32_t slots) {
    return static_cast<std::size_t>(Ring::bytes_for(slots));
}

// A ring over fresh memory, with the creating view as `ring`.
struct RingFixture {
    explicit RingFixture(std::uint32_t slot_count)
        : memory(ring_size_bytes(slot_count)), slots(slot_count) {
        EXPECT_TRUE(Ring::create(memory.get(), memory.size(), slots, &ring));
    }
    Ring view() {
        Ring other;
        EXPECT_TRUE(Ring::attach(memory.get(), memory.size(), slots, &other));
        return other;
    }
    AlignedMemory memory;
    std::uint32_t slots;
    Ring ring;
};

}  // namespace

TEST(SpscRingSetup, CreateRejectsBadArguments) {
    AlignedMemory memory(ring_size_bytes(8) + 64);
    Ring ring;

    EXPECT_FALSE(Ring::create(nullptr, memory.size(), 8, &ring));
    EXPECT_FALSE(Ring::create(memory.get(), memory.size(), 8, nullptr));
    EXPECT_FALSE(
        Ring::create(static_cast<unsigned char*>(memory.get()) + 8, memory.size() - 8, 8, &ring))
        << "misaligned";
    EXPECT_FALSE(Ring::create(memory.get(), ring_size_bytes(8) - 1, 8, &ring)) << "one byte short";
    for (const std::uint32_t slots : {0U, 1U, 3U, 6U, 100U, kMaxRingSlots * 2U}) {
        EXPECT_FALSE(Ring::create(memory.get(), memory.size(), slots, &ring)) << slots << " slots";
    }
    EXPECT_FALSE(ring.valid()) << "a failed create leaves the view untouched";

    EXPECT_TRUE(Ring::create(memory.get(), ring_size_bytes(8), 8, &ring)) << "exactly enough";
    EXPECT_TRUE(ring.valid());
}

TEST(SpscRingSetup, AttachRejectsBadArguments) {
    RingFixture f(8);
    Ring ring;
    EXPECT_FALSE(Ring::attach(nullptr, f.memory.size(), 8, &ring));
    EXPECT_FALSE(Ring::attach(f.memory.get(), f.memory.size(), 8, nullptr));
    EXPECT_FALSE(Ring::attach(f.memory.get(), f.memory.size(), 6, &ring));
    EXPECT_FALSE(Ring::attach(f.memory.get(), ring_size_bytes(8) - 1, 8, &ring));
    EXPECT_FALSE(ring.valid());
}

TEST(SpscRingSetup, AttachRejectsAControlBlockThatCannotBelongToTheRing) {
    RingFixture f(8);
    Ring ring;

    f.memory.control()->head.store(9);  // more queued than there are slots
    f.memory.control()->tail.store(0);
    EXPECT_FALSE(Ring::attach(f.memory.get(), f.memory.size(), 8, &ring));

    f.memory.control()->head.store(0);  // tail ahead of head
    f.memory.control()->tail.store(1);
    EXPECT_FALSE(Ring::attach(f.memory.get(), f.memory.size(), 8, &ring));

    f.memory.control()->head.store(8);  // exactly full is fine
    f.memory.control()->tail.store(0);
    EXPECT_TRUE(Ring::attach(f.memory.get(), f.memory.size(), 8, &ring));
}

TEST(SpscRing, StartsEmpty) {
    RingFixture f(8);
    std::uint64_t out = 77;

    EXPECT_TRUE(f.ring.valid());
    EXPECT_EQ(f.ring.capacity(), 8U);
    EXPECT_EQ(f.ring.size(), 0U);
    EXPECT_EQ(f.ring.dropped(), 0U);
    EXPECT_EQ(f.ring.high_water(), 0U);
    EXPECT_FALSE(f.ring.try_pop(&out));
    EXPECT_EQ(out, 77U) << "a failed pop must not write the output";
}

TEST(SpscRing, ReturnsElementsInFifoOrder) {
    RingFixture f(8);
    for (std::uint64_t i = 0; i < 5; ++i) {
        ASSERT_TRUE(f.ring.try_push(i * 10));
    }
    EXPECT_EQ(f.ring.size(), 5U);
    for (std::uint64_t i = 0; i < 5; ++i) {
        std::uint64_t out = 0;
        ASSERT_TRUE(f.ring.try_pop(&out));
        EXPECT_EQ(out, i * 10);
    }
    EXPECT_EQ(f.ring.size(), 0U);
}

TEST(SpscRing, FullRingDropsTheNewElementAndCountsIt) {
    RingFixture f(8);
    for (std::uint64_t i = 0; i < 8; ++i) {
        ASSERT_TRUE(f.ring.try_push(i));
    }
    EXPECT_EQ(f.ring.size(), 8U);

    EXPECT_FALSE(f.ring.try_push(100));
    EXPECT_FALSE(f.ring.try_push(101));
    EXPECT_EQ(f.ring.dropped(), 2U);
    EXPECT_EQ(f.ring.size(), 8U) << "a rejected push changes nothing but the counter";

    // The oldest elements are intact and nothing rejected got in.
    std::uint64_t out = 0;
    for (std::uint64_t i = 0; i < 8; ++i) {
        ASSERT_TRUE(f.ring.try_pop(&out));
        EXPECT_EQ(out, i);
    }
    EXPECT_FALSE(f.ring.try_pop(&out));

    // Room again after popping.
    EXPECT_TRUE(f.ring.try_push(200));
    ASSERT_TRUE(f.ring.try_pop(&out));
    EXPECT_EQ(out, 200U);
    EXPECT_EQ(f.ring.dropped(), 2U);
}

TEST(SpscRing, SlotIndexWrapsManyTimes) {
    RingFixture f(4);
    std::uint64_t next_in  = 0;
    std::uint64_t next_out = 0;
    std::uint64_t out      = 0;
    for (int round = 0; round < 1000; ++round) {
        const int burst = 1 + round % 4;
        for (int i = 0; i < burst; ++i) {
            ASSERT_TRUE(f.ring.try_push(next_in++));
        }
        for (int i = 0; i < burst; ++i) {
            ASSERT_TRUE(f.ring.try_pop(&out));
            ASSERT_EQ(out, next_out++);
        }
    }
    EXPECT_EQ(f.ring.size(), 0U);
    EXPECT_EQ(f.ring.dropped(), 0U);
}

TEST(SpscRing, CountersSurviveWraparoundAt2To32) {
    RingFixture f(8);
    // Start the free-running counters a few steps short of the wrap. The ring
    // is empty (head == tail), only its position is moved.
    const std::uint32_t start = 0xFFFFFFFCU;
    f.memory.control()->head.store(start);
    f.memory.control()->tail.store(start);
    Ring producer = f.view();
    Ring consumer = f.view();

    for (std::uint64_t i = 0; i < 6; ++i) {  // head ends at 2, past the wrap
        ASSERT_TRUE(producer.try_push(i));
    }
    EXPECT_EQ(f.memory.control()->head.load(), 2U);
    EXPECT_EQ(consumer.size(), 6U) << "head - tail must be right across the wrap";

    std::uint64_t out = 0;
    for (std::uint64_t i = 0; i < 6; ++i) {
        ASSERT_TRUE(consumer.try_pop(&out));
        EXPECT_EQ(out, i);
    }
    EXPECT_FALSE(consumer.try_pop(&out));

    // Fullness is also detected across the wrap.
    f.memory.control()->head.store(start);
    f.memory.control()->tail.store(start);
    Ring fresh = f.view();
    for (std::uint64_t i = 0; i < 8; ++i) {
        ASSERT_TRUE(fresh.try_push(i));
    }
    EXPECT_FALSE(fresh.try_push(8));
    EXPECT_EQ(fresh.size(), 8U);
}

TEST(SpscRing, HighWaterTracksPeakOccupancyAndNeverFalls) {
    RingFixture f(16);
    std::uint64_t out = 0;

    for (std::uint64_t i = 0; i < 5; ++i) {
        ASSERT_TRUE(f.ring.try_push(i));
    }
    EXPECT_EQ(f.ring.high_water(), 5U);
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(f.ring.try_pop(&out));
    }
    EXPECT_EQ(f.ring.high_water(), 5U) << "draining does not lower it";

    for (std::uint64_t i = 0; i < 3; ++i) {
        ASSERT_TRUE(f.ring.try_push(i));
    }
    EXPECT_EQ(f.ring.high_water(), 5U) << "a smaller burst does not change it";

    for (std::uint64_t i = 0; i < 12; ++i) {
        ASSERT_TRUE(f.ring.try_push(i));
    }
    EXPECT_EQ(f.ring.high_water(), 15U);
}

// The producer's copy of the consumer's index can be stale, which overstates
// the occupancy; the recorded mark must still be the true peak.
TEST(SpscRing, HighWaterIsNotInflatedByAStaleIndexCopy) {
    RingFixture f(16);
    Ring consumer     = f.view();
    std::uint64_t out = 0;

    // Keep the occupancy at 1-2 while the producer's cached tail falls far behind.
    for (std::uint64_t i = 0; i < 1000; ++i) {
        ASSERT_TRUE(f.ring.try_push(i));
        if (i % 2 == 1) {
            ASSERT_TRUE(consumer.try_pop(&out));
            ASSERT_TRUE(consumer.try_pop(&out));
        }
    }
    EXPECT_LE(f.ring.high_water(), 2U);
}

TEST(SpscRing, AgreesWithAReferenceModelOnRandomTraffic) {
    constexpr std::uint32_t kSlots = 16;
    RingFixture f(kSlots);
    Ring consumer = f.view();

    // A fixed seed on purpose: the same traffic every run, so a failure reproduces.
    std::mt19937 rng(12345);  // NOLINT(cert-msc32-c,cert-msc51-cpp)
    std::uniform_int_distribution<int> action(0, 99);
    std::deque<std::uint64_t> model;
    std::uint64_t next           = 0;
    std::uint32_t expected_drops = 0;
    std::uint32_t expected_peak  = 0;

    // Three phases of different bias so that the ring spends time empty, full
    // and in between.
    const int push_bias[] = {70, 30, 50};
    for (const int bias : push_bias) {
        for (int step = 0; step < 100000; ++step) {
            if (action(rng) < bias) {
                const bool accepted = f.ring.try_push(next);
                if (model.size() < kSlots) {
                    ASSERT_TRUE(accepted);
                    model.push_back(next);
                    expected_peak = std::max<std::uint32_t>(
                        expected_peak, static_cast<std::uint32_t>(model.size()));
                } else {
                    ASSERT_FALSE(accepted);
                    ++expected_drops;
                }
                ++next;
            } else {
                std::uint64_t out = 0;
                const bool popped = consumer.try_pop(&out);
                ASSERT_EQ(popped, !model.empty());
                if (popped) {
                    ASSERT_EQ(out, model.front());
                    model.pop_front();
                }
            }
            ASSERT_EQ(f.ring.size(), model.size());
        }
    }
    EXPECT_EQ(f.ring.dropped(), expected_drops);
    EXPECT_EQ(f.ring.high_water(), expected_peak);
    EXPECT_GT(expected_drops, 0U) << "the model run must have exercised a full ring";
}

TEST(SpscRing, TheTwoSidesKeepSeparateViewsOfOneRing) {
    RingFixture f(8);
    Ring consumer     = f.view();
    std::uint64_t out = 0;

    EXPECT_FALSE(consumer.try_pop(&out));
    for (std::uint64_t i = 0; i < 5; ++i) {
        ASSERT_TRUE(f.ring.try_push(i));
    }
    for (std::uint64_t i = 0; i < 5; ++i) {
        ASSERT_TRUE(consumer.try_pop(&out));
        EXPECT_EQ(out, i);
    }
    EXPECT_FALSE(consumer.try_pop(&out));
    EXPECT_EQ(f.ring.size(), 0U);
}

// A side that restarts attaches to a ring that is in use. Its private copy of
// the other side's index must start from the shared one: from zero, the
// consumer below would believe slots that were never written are full.
TEST(SpscRing, AttachingMidStreamNeitherLosesNorInventsData) {
    RingFixture f(8);
    std::uint64_t out = 0;
    for (std::uint64_t i = 0; i < 10; ++i) {  // wraps the slots once
        ASSERT_TRUE(f.ring.try_push(i));
        if (i >= 3) {
            Ring early = f.view();
            ASSERT_TRUE(early.try_pop(&out));
        }
    }
    // 10 pushed, 7 popped: elements 7, 8 and 9 remain.
    Ring restarted = f.view();
    for (std::uint64_t expected = 7; expected < 10; ++expected) {
        ASSERT_TRUE(restarted.try_pop(&out));
        EXPECT_EQ(out, expected);
    }
    EXPECT_FALSE(restarted.try_pop(&out)) << "must not read past what was written";

    // A restarted producer keeps going where the old one left off and keeps the
    // high-water mark it had recorded.
    const std::uint32_t peak = f.ring.high_water();
    Ring producer            = f.view();
    EXPECT_EQ(producer.high_water(), peak);
    ASSERT_TRUE(producer.try_push(500));
    ASSERT_TRUE(restarted.try_pop(&out));
    EXPECT_EQ(out, 500U);
}

namespace {

// A payload that checks itself: every field is derived from the sequence, so a
// slot torn between two events, or read before it was written, cannot pass.
TelemetryEvent make_event(std::uint32_t sequence) {
    TelemetryEvent e{};
    e.timestamp_ns = static_cast<std::uint64_t>(sequence) * 3U + 1U;
    e.value        = -static_cast<std::int64_t>(sequence) - 1;
    e.sequence     = sequence;
    e.signal_id    = static_cast<std::uint16_t>(sequence & 0xFFFFU);
    e.flags        = static_cast<std::uint16_t>((sequence >> 16) & 0xFFFFU);
    return e;
}

bool is_consistent(const TelemetryEvent& e) {
    const TelemetryEvent expected = make_event(e.sequence);
    return std::memcmp(&e, &expected, sizeof(e)) == 0;
}

constexpr std::uint32_t kStressEvents = 200000;

}  // namespace

// The producer never waits: when the ring is full it drops, and the consumer
// sees a strictly increasing sequence with gaps. What must hold is that nothing
// is corrupted, duplicated or reordered, and that every event is accounted for.
TEST(SpscRingConcurrent, LossyProducerNeverWaitsAndEveryEventIsAccountedFor) {
    using EventRing = SpscRing<TelemetryEvent>;
    AlignedMemory memory(static_cast<std::size_t>(EventRing::bytes_for(64)));
    EventRing producer;
    EventRing consumer;
    ASSERT_TRUE(EventRing::create(memory.get(), memory.size(), 64, &producer));
    ASSERT_TRUE(EventRing::attach(memory.get(), memory.size(), 64, &consumer));

    std::atomic<bool> producer_done{false};
    std::uint32_t refused  = 0;
    std::uint32_t received = 0;
    bool ordered           = true;
    bool intact            = true;

    std::thread producing([&] {
        for (std::uint32_t seq = 0; seq < kStressEvents; ++seq) {
            if (!producer.try_push(make_event(seq))) {
                ++refused;
            }
        }
        producer_done.store(true, std::memory_order_release);
    });
    std::thread consuming([&] {
        bool have_previous     = false;
        std::uint32_t previous = 0;
        TelemetryEvent e{};
        const auto take = [&] {
            intact        = intact && is_consistent(e);
            ordered       = ordered && (!have_previous || e.sequence > previous);
            previous      = e.sequence;
            have_previous = true;
            ++received;
        };
        for (;;) {
            if (consumer.try_pop(&e)) {
                take();
            } else if (producer_done.load(std::memory_order_acquire)) {
                // Done is seen after everything was pushed, so one more attempt
                // is final: if it finds nothing, nothing more will ever come.
                if (!consumer.try_pop(&e)) {
                    break;
                }
                take();
            } else {
                std::this_thread::yield();
            }
        }
    });
    producing.join();
    consuming.join();

    EXPECT_TRUE(intact) << "an event arrived corrupted";
    EXPECT_TRUE(ordered) << "events arrived out of order or twice";
    EXPECT_EQ(received + refused, kStressEvents)
        << "every event is delivered or counted as dropped";
    EXPECT_EQ(producer.dropped(), refused);
    EXPECT_GT(received, 0U);
}

// Same ring, but the producer retries instead of dropping, so nothing may be
// lost: the consumer must see exactly 0, 1, 2, ... in order. This is what
// checks the release/acquire pairing, since a missing edge shows as a slot read
// before it was written.
TEST(SpscRingConcurrent, ARetryingProducerDeliversEverythingInOrder) {
    using EventRing = SpscRing<TelemetryEvent>;
    AlignedMemory memory(static_cast<std::size_t>(EventRing::bytes_for(16)));
    EventRing producer;
    EventRing consumer;
    ASSERT_TRUE(EventRing::create(memory.get(), memory.size(), 16, &producer));
    ASSERT_TRUE(EventRing::attach(memory.get(), memory.size(), 16, &consumer));

    std::uint32_t received = 0;
    bool in_order          = true;
    bool intact            = true;

    std::thread producing([&] {
        for (std::uint32_t seq = 0; seq < kStressEvents; ++seq) {
            const TelemetryEvent e = make_event(seq);
            while (!producer.try_push(e)) {
                std::this_thread::yield();
            }
        }
    });
    std::thread consuming([&] {
        TelemetryEvent e{};
        while (received < kStressEvents) {
            if (consumer.try_pop(&e)) {
                intact   = intact && is_consistent(e);
                in_order = in_order && e.sequence == received;
                ++received;
            } else {
                std::this_thread::yield();
            }
        }
    });
    producing.join();
    consuming.join();

    EXPECT_TRUE(intact);
    EXPECT_TRUE(in_order);
    EXPECT_EQ(received, kStressEvents);
    EXPECT_EQ(consumer.size(), 0U);
}
