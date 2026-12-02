// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// E4.1: what every implementation of the WebSocket layer shares. The queue of one connection is
// where the promises about sending live (never blocks, bounded, the latest replaces), so they are
// tested here on the queue alone, with no socket and no thread but the ones the test makes.

#include "webhmi/http/websocket.h"
#include "webhmi/http/ws_support.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

using webhmi::http::is_valid_utf8;
using webhmi::http::WsGate;
using webhmi::http::WsOutbox;
using webhmi::http::WsSend;

WsOutbox::Limits limits(std::size_t message, std::size_t queue) {
    WsOutbox::Limits l;
    l.max_message_bytes = message;
    l.max_queue_bytes   = queue;
    return l;
}

std::string pop(WsOutbox* outbox) {
    std::string out;
    return outbox->pop(&out) ? out : std::string("<nothing>");
}

}  // namespace

// ---- the queue of one connection -----------------------------------------------------------

TEST(WsOutbox, GivesWhatWasQueuedInTheOrderItWasQueued) {
    WsOutbox outbox(limits(100, 1000));
    EXPECT_EQ(outbox.push("a"), WsSend::kQueued);
    EXPECT_EQ(outbox.push("bb"), WsSend::kQueued);
    EXPECT_EQ(outbox.push("ccc"), WsSend::kQueued);
    EXPECT_EQ(outbox.queued_bytes(), 6U);
    EXPECT_EQ(pop(&outbox), "a");
    EXPECT_EQ(pop(&outbox), "bb");
    EXPECT_EQ(pop(&outbox), "ccc");
    EXPECT_EQ(pop(&outbox), "<nothing>");
    EXPECT_EQ(outbox.queued_bytes(), 0U);
}

TEST(WsOutbox, AMessageLargerThanTheLimitIsRefusedAndNothingIsQueued) {
    WsOutbox outbox(limits(10, 100));
    EXPECT_EQ(outbox.push(std::string(11, 'x')), WsSend::kTooLarge);
    EXPECT_EQ(outbox.push(std::string(10, 'x')), WsSend::kQueued) << "exactly the limit fits";
    EXPECT_EQ(outbox.push_latest(std::string(11, 'x')), WsSend::kTooLarge);
    EXPECT_EQ(outbox.stats().messages_refused, 2U);
    EXPECT_EQ(outbox.queued_bytes(), 10U);
}

TEST(WsOutbox, WhenTheQueueIsFullTheNewMessageIsRefusedAndWhatWasThereStays) {
    WsOutbox outbox(limits(10, 25));
    EXPECT_EQ(outbox.push(std::string(10, 'a')), WsSend::kQueued);
    EXPECT_EQ(outbox.push(std::string(10, 'b')), WsSend::kQueued);
    EXPECT_EQ(outbox.push(std::string(6, 'c')), WsSend::kFull) << "26 bytes in a queue of 25";
    EXPECT_EQ(outbox.push(std::string(5, 'c')), WsSend::kQueued) << "25 is the limit";
    EXPECT_EQ(outbox.stats().messages_refused, 1U);
    EXPECT_EQ(pop(&outbox), std::string(10, 'a'));
    EXPECT_EQ(outbox.push(std::string(6, 'd')), WsSend::kQueued) << "room again after a pop";
}

TEST(WsOutbox, TheQueueIsNeverSmallerThanTheLargestMessage) {
    // A queue of 5 bytes and a message of 10 would refuse every message of 10 as full.
    WsOutbox outbox(limits(10, 5));
    EXPECT_EQ(outbox.push(std::string(10, 'x')), WsSend::kQueued);
}

TEST(WsOutbox, ALatestMessageTakesThePlaceOfTheOneNotYetWritten) {
    WsOutbox outbox(limits(100, 1000));
    EXPECT_EQ(outbox.push_latest("v1"), WsSend::kQueued);
    EXPECT_EQ(outbox.push_latest("v22"), WsSend::kReplaced);
    EXPECT_EQ(outbox.push_latest("v333"), WsSend::kReplaced);
    EXPECT_EQ(outbox.queued_bytes(), 4U)
        << "one message is held (\"v333\"), whatever the client does";
    EXPECT_EQ(outbox.stats().messages_replaced, 2U);
    EXPECT_EQ(pop(&outbox), "v333");
    EXPECT_EQ(pop(&outbox), "<nothing>");
}

TEST(WsOutbox, ALatestMessageAfterTheLastWasWrittenIsQueuedNotReplaced) {
    WsOutbox outbox(limits(100, 1000));
    EXPECT_EQ(outbox.push_latest("v1"), WsSend::kQueued);
    EXPECT_EQ(pop(&outbox), "v1");
    EXPECT_EQ(outbox.push_latest("v2"), WsSend::kQueued)
        << "a client that keeps up is never told it lost one";
    EXPECT_EQ(outbox.stats().messages_replaced, 0U);
}

TEST(WsOutbox, AReplacementKeepsThePlaceOfTheMessageItReplaces) {
    WsOutbox outbox(limits(100, 1000));
    outbox.push("first");
    outbox.push_latest("old");
    outbox.push("after");
    outbox.push_latest("new");
    EXPECT_EQ(pop(&outbox), "first");
    EXPECT_EQ(pop(&outbox), "new");
    EXPECT_EQ(pop(&outbox), "after");
}

TEST(WsOutbox, APlainMessageIsNeverReplaced) {
    WsOutbox outbox(limits(100, 1000));
    outbox.push("plain");
    EXPECT_EQ(outbox.push_latest("latest"), WsSend::kQueued)
        << "it does not take the place of a plain one";
    EXPECT_EQ(pop(&outbox), "plain");
    EXPECT_EQ(pop(&outbox), "latest");
}

TEST(WsOutbox, ALatestMessageThatDoesNotFitLeavesThePendingOneAlone) {
    WsOutbox outbox(limits(10, 12));
    outbox.push("aaaaaaaa");  // 8 of 12 bytes
    EXPECT_EQ(outbox.push_latest("bb"), WsSend::kQueued);
    // Replacing "bb" by 10 bytes would make 18 of 12.
    EXPECT_EQ(outbox.push_latest(std::string(10, 'c')), WsSend::kFull);
    EXPECT_EQ(pop(&outbox), "aaaaaaaa");
    EXPECT_EQ(pop(&outbox), "bb") << "what was pending was not lost by the refusal";
}

TEST(WsOutbox, AfterCloseNothingIsQueuedAndWhatWasQueuedIsStillGiven) {
    WsOutbox outbox(limits(100, 1000));
    outbox.push("last words");
    outbox.close();
    EXPECT_TRUE(outbox.closed());
    EXPECT_EQ(outbox.push("more"), WsSend::kClosed);
    EXPECT_EQ(outbox.push_latest("more"), WsSend::kClosed);
    EXPECT_EQ(pop(&outbox), "last words");
    EXPECT_EQ(pop(&outbox), "<nothing>");
}

TEST(WsOutbox, TheCountersSaySentReceivedReplacedAndRefused) {
    WsOutbox outbox(limits(4, 8));
    outbox.push("abcd");
    outbox.push_latest("xy");
    outbox.push_latest("xyz");         // replaced
    outbox.push("too long for four");  // refused
    outbox.note_sent(4);
    outbox.note_sent(3);
    outbox.note_received();
    const webhmi::http::WsConnectionStats s = outbox.stats();
    EXPECT_EQ(s.messages_sent, 2U);
    EXPECT_EQ(s.bytes_sent, 7U);
    EXPECT_EQ(s.messages_replaced, 1U);
    EXPECT_EQ(s.messages_refused, 1U);
    EXPECT_EQ(s.messages_received, 1U);
    EXPECT_EQ(s.queued_bytes, 7U);
}

TEST(WsOutbox, ManyThreadsPushingAndOneReadingLoseNothingTheyShouldNotAndCountEveryByte) {
    WsOutbox outbox(limits(64, 1U << 20));
    constexpr int kPushers = 4;
    constexpr int kEach    = 2000;
    std::atomic<bool> done{false};
    std::atomic<std::size_t> popped{0};
    std::thread reader([&] {
        std::string out;
        while (!done.load() || outbox.queued_bytes() > 0) {
            if (outbox.pop(&out)) {
                ++popped;
            }
        }
    });
    std::vector<std::thread> pushers;
    pushers.reserve(kPushers);
    for (int p = 0; p < kPushers; ++p) {
        pushers.emplace_back([&, p] {
            for (int i = 0; i < kEach; ++i) {
                // Half plain, half latest: a plain message is never lost (the queue is large).
                if (i % 2 == 0) {
                    EXPECT_EQ(outbox.push("p" + std::to_string(p)), WsSend::kQueued);
                } else {
                    outbox.push_latest("l");
                }
            }
        });
    }
    for (std::thread& t : pushers) {
        t.join();
    }
    done = true;
    reader.join();
    const webhmi::http::WsConnectionStats s = outbox.stats();
    EXPECT_EQ(outbox.queued_bytes(), 0U);
    // Every plain message came out; of the latest ones, those not replaced did.
    const std::size_t plain  = kPushers * kEach / 2;
    const std::size_t latest = kPushers * kEach / 2;
    EXPECT_EQ(popped.load(), plain + latest - s.messages_replaced);
}

// ---- admission --------------------------------------------------------------------------

TEST(WsGate, AdmitsUpToTheMostAndNoMore) {
    WsGate gate(2);
    EXPECT_FALSE(gate.full());
    EXPECT_TRUE(gate.enter());
    EXPECT_TRUE(gate.enter());
    EXPECT_TRUE(gate.full());
    EXPECT_FALSE(gate.enter()) << "the third is refused, and nothing is held for it";
    EXPECT_EQ(gate.stats().open, 2U);
    gate.leave();
    EXPECT_FALSE(gate.full());
    EXPECT_TRUE(gate.enter()) << "a place given back is a place again";
    const webhmi::http::WsServerStats s = gate.stats();
    EXPECT_EQ(s.open, 2U);
    EXPECT_EQ(s.accepted, 3U);
    EXPECT_EQ(s.closed, 1U);
}

TEST(WsGate, ZeroAdmitsNone) {
    WsGate gate(0);
    EXPECT_TRUE(gate.full());
    EXPECT_FALSE(gate.enter());
    EXPECT_EQ(gate.stats().accepted, 0U);
}

TEST(WsGate, TheRefusalsAreCountedByWhoMadeThem) {
    WsGate gate(1);
    gate.note_refused_by_cap();
    gate.note_refused_by_cap();
    gate.note_refused_by_app();
    EXPECT_EQ(gate.stats().refused_by_cap, 2U);
    EXPECT_EQ(gate.stats().refused_by_app, 1U);
}

TEST(WsGate, IdsAreUniqueAndIncreasingEvenFromManyThreads) {
    WsGate gate(1);
    std::vector<std::thread> threads;
    std::vector<std::vector<std::uint64_t>> got(4);
    threads.reserve(got.size());
    for (std::vector<std::uint64_t>& mine : got) {
        threads.emplace_back([&mine, &gate] {
            for (int i = 0; i < 1000; ++i) {
                mine.push_back(gate.next_id());
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    std::set<std::uint64_t> all;
    for (const std::vector<std::uint64_t>& ids : got) {
        EXPECT_TRUE(std::is_sorted(ids.begin(), ids.end())) << "increasing within a thread";
        all.insert(ids.begin(), ids.end());
    }
    EXPECT_EQ(all.size(), 4000U) << "no id twice";
    EXPECT_EQ(*all.begin(), 1U) << "from 1";
}

TEST(WsGate, NeverAdmitsMoreThanTheMostWhateverTheThreadsDo) {
    WsGate gate(3);
    std::atomic<int> inside{0};
    std::atomic<int> most{0};
    std::vector<std::thread> threads;
    threads.reserve(8);
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 5000; ++i) {
                if (gate.enter()) {
                    const int now = inside.fetch_add(1) + 1;
                    int seen      = most.load();
                    while (now > seen && !most.compare_exchange_weak(seen, now)) {
                    }
                    inside.fetch_sub(1);
                    gate.leave();
                }
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    EXPECT_LE(most.load(), 3);
    EXPECT_EQ(gate.stats().open, 0U);
}

// ---- UTF-8 ------------------------------------------------------------------------------

TEST(Utf8, AcceptsWhatIsValidAtEveryLength) {
    EXPECT_TRUE(is_valid_utf8(""));
    EXPECT_TRUE(is_valid_utf8("plain ASCII, with {\"json\":1}"));
    EXPECT_TRUE(is_valid_utf8("\xC3\xA9"));              // U+00E9, two bytes
    EXPECT_TRUE(is_valid_utf8("\xE2\x82\xAC"));          // U+20AC, three
    EXPECT_TRUE(is_valid_utf8("\xF0\x9F\x98\x80"));      // U+1F600, four
    EXPECT_TRUE(is_valid_utf8(std::string("a\0b", 3)));  // a NUL is valid
}

TEST(Utf8, AcceptsTheEdgesOfEveryRange) {
    EXPECT_TRUE(is_valid_utf8("\xC2\x80"));          // U+0080, the first of two bytes
    EXPECT_TRUE(is_valid_utf8("\xDF\xBF"));          // U+07FF, the last
    EXPECT_TRUE(is_valid_utf8("\xE0\xA0\x80"));      // U+0800, the first of three
    EXPECT_TRUE(is_valid_utf8("\xED\x9F\xBF"));      // U+D7FF, just before the surrogates
    EXPECT_TRUE(is_valid_utf8("\xEE\x80\x80"));      // U+E000, just after them
    EXPECT_TRUE(is_valid_utf8("\xEF\xBF\xBF"));      // U+FFFF
    EXPECT_TRUE(is_valid_utf8("\xF0\x90\x80\x80"));  // U+10000, the first of four
    EXPECT_TRUE(is_valid_utf8("\xF4\x8F\xBF\xBF"));  // U+10FFFF, the last there is
}

TEST(Utf8, RefusesWhatIsNotValid) {
    EXPECT_FALSE(is_valid_utf8("\x80"));          // a continuation with no lead
    EXPECT_FALSE(is_valid_utf8("\xC3"));          // cut short
    EXPECT_FALSE(is_valid_utf8("\xE2\x82"));      // cut short
    EXPECT_FALSE(is_valid_utf8("\xF0\x9F\x98"));  // cut short
    EXPECT_FALSE(is_valid_utf8("\xC3\x28"));      // a lead and then not a continuation
    EXPECT_FALSE(is_valid_utf8("\xE2\x28\xA1"));
    EXPECT_FALSE(is_valid_utf8("\xC0\x80"));          // overlong NUL
    EXPECT_FALSE(is_valid_utf8("\xC1\xBF"));          // overlong
    EXPECT_FALSE(is_valid_utf8("\xE0\x80\x80"));      // overlong, three bytes
    EXPECT_FALSE(is_valid_utf8("\xF0\x80\x80\x80"));  // overlong, four bytes
    EXPECT_FALSE(is_valid_utf8("\xED\xA0\x80"));      // U+D800, a surrogate
    EXPECT_FALSE(is_valid_utf8("\xED\xBF\xBF"));      // U+DFFF
    EXPECT_FALSE(is_valid_utf8("\xF4\x90\x80\x80"));  // U+110000, past the end
    EXPECT_FALSE(is_valid_utf8("\xF5\x80\x80\x80"));  // a lead that cannot start anything
    EXPECT_FALSE(is_valid_utf8("\xFF"));
    EXPECT_FALSE(is_valid_utf8("ok then \xC3"));  // valid, and then not
}
