// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/bridge/triple_buffer.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

#include <gtest/gtest.h>

#include "aligned_memory.h"
#include "webhmi/bridge/contract.h"

using namespace webhmi::bridge;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::AlignedMemory;

namespace {

using Mailbox = TripleBuffer<Setpoints>;

// Every field derived from `n`, so a buffer that is half one value and half
// another cannot pass.
Setpoints make_setpoints(std::int64_t n) {
    Setpoints s;
    s.timestamp_ns = static_cast<std::uint64_t>(n) * 5U + 1U;
    s.values[0]    = n;
    s.values[1]    = -n;
    s.values[2]    = n * 1000003;
    return s;
}

bool is_consistent(const Setpoints& s) {
    const Setpoints expected = make_setpoints(s.values[0]);
    return std::memcmp(&s, &expected, sizeof(s)) == 0;
}

// The three indices must always be a permutation of {0, 1, 2}: every buffer has
// exactly one owner.
bool is_permutation(MailboxControl* c) {
    const std::uint32_t a = c->back;
    const std::uint32_t b = c->front;
    const std::uint32_t m = c->middle.load() & 3U;
    return a < 3 && b < 3 && m < 3 && a != b && a != m && b != m;
}

struct MailboxFixture {
    MailboxFixture() : memory(static_cast<std::size_t>(Mailbox::bytes_for())) {
        EXPECT_TRUE(Mailbox::create(memory.get(), memory.size(), &producer));
        EXPECT_TRUE(Mailbox::attach(memory.get(), memory.size(), &consumer));
    }
    AlignedMemory memory;
    Mailbox producer;
    Mailbox consumer;
};

}  // namespace

TEST(TripleBufferSetup, RejectsBadArguments) {
    AlignedMemory memory(static_cast<std::size_t>(Mailbox::bytes_for()) + 64);
    Mailbox view;

    EXPECT_FALSE(Mailbox::create(nullptr, memory.size(), &view));
    EXPECT_FALSE(Mailbox::create(memory.get(), memory.size(), nullptr));
    EXPECT_FALSE(
        Mailbox::create(static_cast<unsigned char*>(memory.get()) + 8, memory.size() - 8, &view))
        << "misaligned";
    EXPECT_FALSE(
        Mailbox::create(memory.get(), static_cast<std::size_t>(Mailbox::bytes_for()) - 1, &view))
        << "one byte short";
    EXPECT_FALSE(view.valid());

    EXPECT_TRUE(
        Mailbox::create(memory.get(), static_cast<std::size_t>(Mailbox::bytes_for()), &view));
    EXPECT_TRUE(view.valid());
}

TEST(TripleBufferSetup, AttachRefusesIndicesThatAreNotAPermutation) {
    MailboxFixture f;
    auto* c = f.memory.as<MailboxControl>();
    Mailbox view;

    const struct {
        std::uint32_t back;
        std::uint32_t front;
        std::uint32_t middle;
    } bad[] = {
        {0, 0, 1},                              // two buffers claimed by one owner
        {0, 2, 0}, {1, 1, 1}, {3, 2, 1},        // out of range
        {0, 3, 1}, {0, 2, 3}, {0, 2, 1U | 8U},  // a stray high bit
    };
    for (const auto& b : bad) {
        c->back  = b.back;
        c->front = b.front;
        c->middle.store(b.middle);
        EXPECT_FALSE(Mailbox::attach(f.memory.get(), f.memory.size(), &view))
            << b.back << ' ' << b.front << ' ' << b.middle;
    }
    c->back  = 2;  // any permutation is fine, flag or not
    c->front = 0;
    c->middle.store(1U | 4U);
    EXPECT_TRUE(Mailbox::attach(f.memory.get(), f.memory.size(), &view));
}

TEST(TripleBuffer, StartsWithZeroesAndNothingNew) {
    MailboxFixture f;
    EXPECT_FALSE(f.consumer.update());

    Setpoints zero;
    std::memset(&zero, 0, sizeof(zero));
    EXPECT_EQ(std::memcmp(&f.consumer.latest(), &zero, sizeof(zero)), 0);
    EXPECT_TRUE(is_permutation(f.memory.as<MailboxControl>()));
}

TEST(TripleBuffer, DeliversAPublishedValueOnce) {
    MailboxFixture f;
    f.producer.publish(make_setpoints(7));

    ASSERT_TRUE(f.consumer.update());
    EXPECT_EQ(f.consumer.latest().values[0], 7);
    EXPECT_TRUE(is_consistent(f.consumer.latest()));

    EXPECT_FALSE(f.consumer.update()) << "nothing new since";
    EXPECT_EQ(f.consumer.latest().values[0], 7) << "the value stays available";
}

TEST(TripleBuffer, SeveralPublishesBetweenUpdatesCollapseToTheLastOne) {
    MailboxFixture f;
    for (std::int64_t n = 1; n <= 5; ++n) {
        f.producer.publish(make_setpoints(n));
    }
    ASSERT_TRUE(f.consumer.update());
    EXPECT_EQ(f.consumer.latest().values[0], 5);
    EXPECT_FALSE(f.consumer.update());
}

TEST(TripleBuffer, TheConsumersValueIsNotDisturbedByLaterPublishes) {
    MailboxFixture f;
    f.producer.publish(make_setpoints(1));
    ASSERT_TRUE(f.consumer.update());
    const Setpoints& held = f.consumer.latest();

    // However much the producer publishes, the buffer the consumer holds is its
    // own until it calls update() again.
    for (std::int64_t n = 2; n < 50; ++n) {
        f.producer.publish(make_setpoints(n));
        EXPECT_EQ(held.values[0], 1);
        EXPECT_TRUE(is_consistent(held));
    }
}

TEST(TripleBuffer, EveryBufferHasExactlyOneOwnerAfterAnySequenceOfOperations) {
    MailboxFixture f;
    auto* c = f.memory.as<MailboxControl>();

    // A deterministic mix of publishes and updates, with the invariant checked
    // after each step and the delivered value checked against a model.
    std::int64_t published = 0;
    std::int64_t seen      = 0;
    bool fresh             = false;
    std::uint32_t lcg      = 1;
    for (int step = 0; step < 20000; ++step) {
        lcg = lcg * 1664525U + 1013904223U;
        if (((lcg >> 16) & 3U) != 0) {  // publish three times in four
            f.producer.publish(make_setpoints(++published));
            fresh = true;
        } else {
            const bool took = f.consumer.update();
            ASSERT_EQ(took, fresh);
            if (took) {
                seen  = published;
                fresh = false;
            }
            ASSERT_EQ(f.consumer.latest().values[0], seen);
        }
        ASSERT_TRUE(is_permutation(c)) << "after step " << step;
    }
}

// Either side can restart: the indices it needs are in the shared block, not in
// the process that died.
TEST(TripleBuffer, ARestartedSideFindsItsBufferAgain) {
    MailboxFixture f;
    f.producer.publish(make_setpoints(1));
    ASSERT_TRUE(f.consumer.update());
    f.producer.publish(make_setpoints(2));

    Mailbox producer2;
    Mailbox consumer2;
    ASSERT_TRUE(Mailbox::attach(f.memory.get(), f.memory.size(), &producer2));
    ASSERT_TRUE(Mailbox::attach(f.memory.get(), f.memory.size(), &consumer2));

    producer2.publish(make_setpoints(3));
    ASSERT_TRUE(consumer2.update());
    EXPECT_EQ(consumer2.latest().values[0], 3);
    EXPECT_TRUE(is_permutation(f.memory.as<MailboxControl>()));
}

// A producer publishing as fast as it can and a consumer polling as fast as it
// can. Buffers are plain memory, so ThreadSanitizer checks that a buffer is
// never touched by both sides, which is the whole protocol.
TEST(TripleBufferConcurrent, ConsumerSeesWholeValuesInIncreasingOrderAndTheLastOne) {
    constexpr std::int64_t kPublishes = 300000;
    MailboxFixture f;

    std::uint64_t seen      = 0;
    std::uint64_t torn      = 0;
    std::uint64_t regressed = 0;
    std::int64_t last       = 0;
    bool timed_out          = false;

    std::thread producing([&] {
        for (std::int64_t n = 1; n <= kPublishes; ++n) {
            f.producer.publish(make_setpoints(n));
        }
    });
    std::thread consuming([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (last < kPublishes) {
            if (f.consumer.update()) {
                const Setpoints& s = f.consumer.latest();
                ++seen;
                if (!is_consistent(s)) {
                    ++torn;
                }
                if (s.values[0] <= last) {
                    ++regressed;
                }
                last = s.values[0];
            } else if (std::chrono::steady_clock::now() > deadline) {
                timed_out = true;
                return;
            }
        }
    });
    producing.join();
    consuming.join();

    EXPECT_FALSE(timed_out) << "the last published value was never delivered";
    EXPECT_EQ(torn, 0U) << "a buffer was seen half-written";
    EXPECT_EQ(regressed, 0U) << "an older value was delivered after a newer one";
    EXPECT_EQ(last, kPublishes);
    EXPECT_GT(seen, 0U);
}
