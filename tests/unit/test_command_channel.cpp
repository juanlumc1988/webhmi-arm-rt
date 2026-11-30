// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/bridge/command_channel.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "aligned_memory.h"
#include "webhmi/bridge/clock.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/spsc_ring.h"

using namespace webhmi::bridge;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::AlignedMemory;

namespace {

Command make(std::uint32_t id, CommandType type, std::int64_t argument,
             std::uint16_t reserved = 0) {
    Command c{};
    c.id       = id;
    c.type     = static_cast<std::uint16_t>(type);
    c.argument = argument;
    c.reserved = reserved;
    return c;
}

Command make_raw_type(std::uint32_t id, std::uint16_t type, std::int64_t argument) {
    Command c{};
    c.id       = id;
    c.type     = type;
    c.argument = argument;
    return c;
}

// A ring of commands with the web side's view and the RT side's view of it.
struct CommandRing {
    explicit CommandRing(std::uint32_t slots)
        : memory(static_cast<std::size_t>(SpscRing<Command>::bytes_for(slots))) {
        EXPECT_TRUE(SpscRing<Command>::create(memory.get(), memory.size(), slots, &web_view));
        EXPECT_TRUE(SpscRing<Command>::attach(memory.get(), memory.size(), slots, &rt_view));
    }
    AlignedMemory memory;
    SpscRing<Command> web_view;
    SpscRing<Command> rt_view;
};

}  // namespace

// ---------------------------------------------------------------------------
// validate_command
// ---------------------------------------------------------------------------

TEST(ValidateCommand, AcceptsEachTypeWithAnArgumentInRange) {
    EXPECT_EQ(validate_command(make(1, CommandType::kNop, 0)), CommandStatus::kValid);
    EXPECT_EQ(validate_command(make(1, CommandType::kResetCounters, 0)), CommandStatus::kValid);
    for (std::int64_t mode = 0; mode <= kMaxMode; ++mode) {
        EXPECT_EQ(validate_command(make(1, CommandType::kSetMode, mode)), CommandStatus::kValid)
            << "mode " << mode;
    }
    EXPECT_EQ(validate_command(make(0xFFFFFFFFU, CommandType::kNop, 0)), CommandStatus::kValid)
        << "any non-zero id";
}

TEST(ValidateCommand, RefusesEachFaultForItsOwnReason) {
    EXPECT_EQ(validate_command(make(0, CommandType::kNop, 0)), CommandStatus::kBadId);

    EXPECT_EQ(validate_command(make(1, CommandType::kNop, 0, 1)), CommandStatus::kReservedNotZero);
    EXPECT_EQ(validate_command(make(1, CommandType::kNop, 0, 0x8000)),
              CommandStatus::kReservedNotZero);

    for (const unsigned type : {3U, 4U, 255U, 256U, 0x7FFFU, 0xFFFFU}) {
        EXPECT_EQ(validate_command(make_raw_type(1, static_cast<std::uint16_t>(type), 0)),
                  CommandStatus::kUnknownType)
            << "type " << type;
    }

    for (const std::int64_t bad_mode :
         {static_cast<std::int64_t>(-1), kMaxMode + 1, std::int64_t{1000}, std::int64_t{INT64_MAX},
          std::int64_t{INT64_MIN}}) {
        EXPECT_EQ(validate_command(make(1, CommandType::kSetMode, bad_mode)),
                  CommandStatus::kBadArgument)
            << "mode " << bad_mode;
    }
    EXPECT_EQ(validate_command(make(1, CommandType::kNop, 1)), CommandStatus::kBadArgument);
    EXPECT_EQ(validate_command(make(1, CommandType::kResetCounters, -1)),
              CommandStatus::kBadArgument);
}

TEST(ValidateCommand, ChecksInAFixedOrderSoTheReasonIsPredictable) {
    // Several faults at once: the first in the order id, reserved, type, argument.
    EXPECT_EQ(validate_command(make_raw_type(0, 99, 5)), CommandStatus::kBadId);
    Command c  = make_raw_type(1, 99, 5);
    c.reserved = 1;
    EXPECT_EQ(validate_command(c), CommandStatus::kReservedNotZero);
    EXPECT_EQ(validate_command(make_raw_type(1, 99, 5)), CommandStatus::kUnknownType);
}

TEST(ValidateCommand, EveryOutcomeHasADistinctDescription) {
    const CommandStatus all[] = {CommandStatus::kValid, CommandStatus::kBadId,
                                 CommandStatus::kReservedNotZero, CommandStatus::kUnknownType,
                                 CommandStatus::kBadArgument};
    std::set<std::string> seen;
    for (const CommandStatus s : all) {
        const std::string text = to_string(s);
        EXPECT_NE(text, "unknown");
        seen.insert(text);
    }
    EXPECT_EQ(seen.size(), sizeof(all) / sizeof(all[0]));

    std::set<std::string> results;
    for (const SendResult r : {SendResult::kQueued, SendResult::kInvalid, SendResult::kFull}) {
        const std::string text = to_string(r);
        EXPECT_NE(text, "unknown");
        results.insert(text);
    }
    EXPECT_EQ(results.size(), 3U);
}

// ---------------------------------------------------------------------------
// CommandSender
// ---------------------------------------------------------------------------

TEST(CommandSender, QueuesAWellFormedCommandWithItsIdAndTimestamp) {
    CommandRing ch(8);
    std::uint64_t now = 1000;
    CommandSender sender(&ch.web_view, 1, [&] { return now; });

    std::uint32_t id = 0;
    ASSERT_EQ(sender.send(CommandType::kSetMode, 2, &id), SendResult::kQueued);
    EXPECT_EQ(id, 1U);

    Command got{};
    ASSERT_TRUE(ch.rt_view.try_pop(&got));
    EXPECT_EQ(got.id, 1U);
    EXPECT_EQ(got.type, static_cast<std::uint16_t>(CommandType::kSetMode));
    EXPECT_EQ(got.argument, 2);
    EXPECT_EQ(got.timestamp_ns, 1000U);
    EXPECT_EQ(got.reserved, 0U);
    EXPECT_EQ(sender.counters().queued, 1U);
}

TEST(CommandSender, IdsGoUpFromOneAndSkipZeroWhenTheyWrap) {
    CommandRing ch(8);
    CommandSender sender(&ch.web_view, 0xFFFFFFFEU);  // close to the wrap
    std::uint32_t ids[4] = {};
    for (std::uint32_t& id : ids) {
        ASSERT_EQ(sender.send(CommandType::kNop, 0, &id), SendResult::kQueued);
    }
    EXPECT_EQ(ids[0], 0xFFFFFFFEU);
    EXPECT_EQ(ids[1], 0xFFFFFFFFU);
    EXPECT_EQ(ids[2], 1U) << "0 is never assigned: the receiver treats it as 'never sent'";
    EXPECT_EQ(ids[3], 2U);

    CommandRing other(8);
    CommandSender from_zero(&other.web_view, 0);
    std::uint32_t id = 99;
    ASSERT_EQ(from_zero.send(CommandType::kNop, 0, &id), SendResult::kQueued);
    EXPECT_EQ(id, 1U) << "a first id of 0 is taken as 1";
}

TEST(CommandSender, RefusesAnInvalidCommandWithoutQueueingItAndSaysWhoseFaultItWas) {
    CommandRing ch(8);
    CommandSender sender(&ch.web_view);
    std::uint32_t id = 0;

    EXPECT_EQ(sender.send(CommandType::kSetMode, 9, &id), SendResult::kInvalid);
    EXPECT_EQ(id, 1U) << "the id is reported, so the refusal can be correlated";
    // A type nobody defined, as a damaged or hostile caller could pass. Casting an
    // out-of-range value to an enum class with a fixed underlying type is
    // well-defined, and what is under test is what the sender does with it.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    EXPECT_EQ(sender.send(static_cast<CommandType>(77), 0), SendResult::kInvalid);
    EXPECT_EQ(sender.counters().rejected_invalid, 2U);
    EXPECT_EQ(sender.counters().queued, 0U);

    Command got{};
    EXPECT_FALSE(ch.rt_view.try_pop(&got)) << "nothing invalid reaches the ring";
}

TEST(CommandSender, ASaturatedQueueRefusesAtOnceAndNeverBlocks) {
    CommandRing ch(4);
    CommandSender sender(&ch.web_view);

    int queued = 0;
    for (int i = 0; i < 4; ++i) {
        queued += sender.send(CommandType::kNop, 0) == SendResult::kQueued ? 1 : 0;
    }
    EXPECT_EQ(queued, 4);

    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 10000; ++i) {
        ASSERT_EQ(sender.send(CommandType::kNop, 0), SendResult::kFull);
    }
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5))
        << "10000 refusals in a row: it must not wait for the consumer";
    EXPECT_EQ(sender.counters().rejected_full, 10000U);
    EXPECT_EQ(sender.counters().queued, 4U);

    // The four that fit are intact and in order, and there is room again after a pop.
    Command got{};
    for (std::uint32_t expected = 1; expected <= 4; ++expected) {
        ASSERT_TRUE(ch.rt_view.try_pop(&got));
        EXPECT_EQ(got.id, expected);
    }
    EXPECT_EQ(sender.send(CommandType::kNop, 0), SendResult::kQueued);
}

TEST(CommandSender, TheAuditHookSeesEveryAttemptWhateverItsOutcome) {
    CommandRing ch(2);
    std::uint64_t now = 0;
    CommandSender sender(&ch.web_view, 1, [&] { return ++now; });
    std::vector<AuditRecord> trail;
    sender.set_audit_hook([&](const AuditRecord& r) { trail.push_back(r); });

    sender.send(CommandType::kSetMode, 1);   // queued
    sender.send(CommandType::kSetMode, 99);  // invalid
    sender.send(CommandType::kNop, 0);       // queued
    sender.send(CommandType::kNop, 0);       // full

    ASSERT_EQ(trail.size(), 4U);
    EXPECT_EQ(trail[0].result, SendResult::kQueued);
    EXPECT_EQ(trail[0].validation, CommandStatus::kValid);
    EXPECT_EQ(trail[0].command.id, 1U);
    EXPECT_EQ(trail[0].command.argument, 1);

    EXPECT_EQ(trail[1].result, SendResult::kInvalid);
    EXPECT_EQ(trail[1].validation, CommandStatus::kBadArgument);
    EXPECT_EQ(trail[1].command.argument, 99) << "the record has the command as it was asked for";

    EXPECT_EQ(trail[2].result, SendResult::kQueued);
    EXPECT_EQ(trail[3].result, SendResult::kFull);
    EXPECT_EQ(trail[3].validation, CommandStatus::kValid) << "a valid command that did not fit";

    // Ids and timestamps are in the trail in the order of the attempts.
    for (std::size_t i = 0; i < trail.size(); ++i) {
        EXPECT_EQ(trail[i].command.id, i + 1);
        EXPECT_EQ(trail[i].command.timestamp_ns, i + 1);
    }
}

TEST(CommandSender, WorksWithoutAnAuditHookAndCanReplaceIt) {
    CommandRing ch(8);
    CommandSender sender(&ch.web_view);
    EXPECT_EQ(sender.send(CommandType::kNop, 0), SendResult::kQueued);

    int first  = 0;
    int second = 0;
    sender.set_audit_hook([&](const AuditRecord&) { ++first; });
    sender.send(CommandType::kNop, 0);
    sender.set_audit_hook([&](const AuditRecord&) { ++second; });
    sender.send(CommandType::kNop, 0);
    sender.set_audit_hook(CommandSender::AuditHook());
    sender.send(CommandType::kNop, 0);
    EXPECT_EQ(first, 1);
    EXPECT_EQ(second, 1);
}

TEST(CommandSender, StampsTheBridgesClockWhenNoneIsGiven) {
    CommandRing ch(8);
    CommandSender sender(&ch.web_view);
    const std::uint64_t before = monotonic_ns();
    ASSERT_EQ(sender.send(CommandType::kNop, 0), SendResult::kQueued);
    const std::uint64_t after = monotonic_ns();

    Command got{};
    ASSERT_TRUE(ch.rt_view.try_pop(&got));
    EXPECT_GE(got.timestamp_ns, before);
    EXPECT_LE(got.timestamp_ns, after);
}

// ---------------------------------------------------------------------------
// CommandReceiver
// ---------------------------------------------------------------------------

TEST(CommandReceiver, EmptyReportsEmptyAndLeavesTheOutputAlone) {
    CommandRing ch(8);
    CommandReceiver receiver(&ch.rt_view);
    Command out = make(77, CommandType::kNop, 0);
    EXPECT_EQ(receiver.poll(&out), PollResult::kEmpty);
    EXPECT_EQ(out.id, 77U);
    EXPECT_EQ(receiver.received(), 0U);
    EXPECT_EQ(receiver.rejected(), 0U);
    EXPECT_EQ(receiver.last_rejection(), CommandStatus::kValid);
}

TEST(CommandReceiver, DeliversValidCommandsInOrder) {
    CommandRing ch(8);
    CommandSender sender(&ch.web_view);
    CommandReceiver receiver(&ch.rt_view);
    sender.send(CommandType::kSetMode, 1);
    sender.send(CommandType::kNop, 0);
    sender.send(CommandType::kSetMode, 3);

    Command out{};
    ASSERT_EQ(receiver.poll(&out), PollResult::kCommand);
    EXPECT_EQ(out.id, 1U);
    ASSERT_EQ(receiver.poll(&out), PollResult::kCommand);
    EXPECT_EQ(out.id, 2U);
    ASSERT_EQ(receiver.poll(&out), PollResult::kCommand);
    EXPECT_EQ(out.id, 3U);
    EXPECT_EQ(out.argument, 3);
    EXPECT_EQ(receiver.poll(&out), PollResult::kEmpty);
    EXPECT_EQ(receiver.received(), 3U);
}

// The reason the receiver validates again: these did not come from a sender.
TEST(CommandReceiver, DropsAnEntryThatFailsValidationAndNeverHandsItOver) {
    CommandRing ch(8);
    CommandReceiver receiver(&ch.rt_view);
    ASSERT_TRUE(ch.web_view.try_push(make(0, CommandType::kNop, 0)));
    ASSERT_TRUE(ch.web_view.try_push(make(2, CommandType::kSetMode, 99)));
    ASSERT_TRUE(ch.web_view.try_push(make_raw_type(3, 500, 0)));
    ASSERT_TRUE(ch.web_view.try_push(make(4, CommandType::kNop, 0, 7)));

    Command out                    = make(1234, CommandType::kNop, 0);
    const CommandStatus expected[] = {CommandStatus::kBadId, CommandStatus::kBadArgument,
                                      CommandStatus::kUnknownType, CommandStatus::kReservedNotZero};
    for (const CommandStatus reason : expected) {
        EXPECT_EQ(receiver.poll(&out), PollResult::kRejected);
        EXPECT_EQ(receiver.last_rejection(), reason);
    }
    EXPECT_EQ(out.id, 1234U) << "a rejected entry is never copied to the caller";
    EXPECT_EQ(receiver.rejected(), 4U);
    EXPECT_EQ(receiver.received(), 0U);
    EXPECT_EQ(receiver.poll(&out), PollResult::kEmpty);
}

TEST(CommandReceiver, KeepsTheOrderOfTheValidOnesAmongInvalidOnes) {
    CommandRing ch(16);
    CommandReceiver receiver(&ch.rt_view);
    ASSERT_TRUE(ch.web_view.try_push(make(1, CommandType::kNop, 0)));
    ASSERT_TRUE(ch.web_view.try_push(make(0, CommandType::kNop, 0)));  // invalid
    ASSERT_TRUE(ch.web_view.try_push(make(3, CommandType::kNop, 0)));
    ASSERT_TRUE(ch.web_view.try_push(make(4, CommandType::kSetMode, -5)));  // invalid
    ASSERT_TRUE(ch.web_view.try_push(make(5, CommandType::kNop, 0)));

    std::vector<std::uint32_t> delivered;
    Command out{};
    for (int i = 0; i < 5; ++i) {
        if (receiver.poll(&out) == PollResult::kCommand) {
            delivered.push_back(out.id);
        }
    }
    EXPECT_EQ(delivered, (std::vector<std::uint32_t>{1, 3, 5}));
    EXPECT_EQ(receiver.rejected(), 2U);
}

TEST(CommandReceiver, TakesExactlyOneEntryPerPoll) {
    CommandRing ch(32);
    CommandReceiver receiver(&ch.rt_view);
    for (int i = 0; i < 20; ++i) {
        ASSERT_TRUE(ch.web_view.try_push(make_raw_type(0, 99, 0)));  // 20 invalid entries
    }
    Command out{};
    EXPECT_EQ(receiver.poll(&out), PollResult::kRejected);
    EXPECT_EQ(ch.rt_view.size(), 19U) << "one poll, one entry, even when it is rejected";
    EXPECT_EQ(receiver.poll(&out), PollResult::kRejected);
    EXPECT_EQ(ch.rt_view.size(), 18U);
}

// Sender in one thread, receiver in another, over a small ring. Every command
// is retried until it fits, so none may be lost, duplicated or reordered, and
// the receiver sees exactly what the sender queued. A retry is a new request
// with a new id, so the ids of the commands that arrive increase but have gaps;
// what must be gap-free is the sequence of arguments, which the sender only
// advances once a command was accepted.
TEST(CommandChannelConcurrent, EveryCommandArrivesOnceAndInOrder) {
    constexpr std::uint32_t kCommands = 100000;
    CommandRing ch(16);
    CommandSender sender(&ch.web_view);
    CommandReceiver receiver(&ch.rt_view);

    std::uint32_t received    = 0;
    std::uint32_t previous_id = 0;
    bool in_order             = true;
    bool intact               = true;

    std::thread web([&] {
        for (std::uint32_t i = 0; i < kCommands; ++i) {
            const std::int64_t mode = i % (kMaxMode + 1);
            while (sender.send(CommandType::kSetMode, mode) == SendResult::kFull) {
                std::this_thread::yield();
            }
        }
    });
    std::thread rt([&] {
        Command out{};
        while (received < kCommands) {
            const PollResult r = receiver.poll(&out);
            if (r == PollResult::kCommand) {
                ++received;
                in_order    = in_order && out.id > previous_id;
                previous_id = out.id;
                intact      = intact &&
                         out.argument == static_cast<std::int64_t>((received - 1) % (kMaxMode + 1));
            } else if (r == PollResult::kRejected) {
                intact = false;
            } else {
                std::this_thread::yield();
            }
        }
    });
    web.join();
    rt.join();

    EXPECT_TRUE(in_order);
    EXPECT_TRUE(intact);
    EXPECT_EQ(received, kCommands);
    EXPECT_EQ(receiver.rejected(), 0U);
    EXPECT_EQ(sender.counters().queued, kCommands);
    EXPECT_EQ(previous_id, kCommands + sender.counters().rejected_full)
        << "every attempt took an id, those refused as full included";
}
