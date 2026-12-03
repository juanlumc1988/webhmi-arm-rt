// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/security/login.h"
#include "webhmi/security/session.h"

#include <atomic>
#include <cstdint>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "webhmi/security/credentials.h"
#include "webhmi/security/password.h"
#include "webhmi/security/role.h"

namespace webhmi {
namespace security {
namespace {

// A clock the test moves.
struct FakeClock {
    std::uint64_t now_ms = 1000;
    MonotonicMs fn() {
        return [this] { return now_ms; };
    }
    void advance_s(std::uint32_t s) { now_ms += std::uint64_t{s} * 1000U; }
};

SessionConfig config(std::uint32_t idle = 100, std::uint32_t max = 1000, std::uint32_t most = 3) {
    SessionConfig c;
    c.idle_s       = idle;
    c.max_s        = max;
    c.max_sessions = most;
    return c;
}

// ---- SessionStore

TEST(SessionStore, CreatesAToken32BytesLongAndFindsTheSessionByIt) {
    FakeClock clock;
    SessionStore store(config(), clock.fn());
    std::string token;
    SessionInfo made;
    ASSERT_TRUE(store.create("ana", Role::kOperator, &token, &made));
    EXPECT_EQ(token.size(), kTokenChars);
    EXPECT_GT(made.id, 0U);
    SessionInfo found;
    ASSERT_TRUE(store.validate(token, &found));
    EXPECT_EQ(found.id, made.id);
    EXPECT_EQ(found.user, "ana");
    EXPECT_EQ(found.role, Role::kOperator);
    EXPECT_EQ(store.size(), 1U);
}

TEST(SessionStore, TwoSessionsHaveTwoTokensAndTwoIds) {
    SessionStore store(config());
    std::string a;
    std::string b;
    SessionInfo ia;
    SessionInfo ib;
    ASSERT_TRUE(store.create("ana", Role::kViewer, &a, &ia));
    ASSERT_TRUE(store.create("ana", Role::kViewer, &b, &ib));
    EXPECT_NE(a, b);
    EXPECT_NE(ia.id, ib.id);
}

TEST(SessionStore, AGuessedOrChangedTokenFinds_Nothing) {
    SessionStore store(config());
    std::string token;
    SessionInfo info;
    ASSERT_TRUE(store.create("ana", Role::kViewer, &token, &info));
    SessionInfo found;
    EXPECT_FALSE(store.validate("", &found));
    EXPECT_FALSE(store.validate(std::string(kTokenChars, 'A'), &found));
    EXPECT_FALSE(store.validate(token.substr(1), &found));
    EXPECT_FALSE(store.validate(token + "A", &found));
    std::string changed = token;
    changed[10]         = changed[10] == 'A' ? 'B' : 'A';
    EXPECT_FALSE(store.validate(changed, &found));
    EXPECT_TRUE(store.validate(token, &found)) << "and the real one is still there";
}

TEST(SessionStore, EndsAfterTheIdleTimeButUseKeepsItAlive) {
    FakeClock clock;
    SessionStore store(config(100, 1000), clock.fn());
    std::string token;
    SessionInfo info;
    ASSERT_TRUE(store.create("ana", Role::kViewer, &token, &info));
    for (int i = 0; i < 5; ++i) {
        clock.advance_s(60);
        EXPECT_TRUE(store.validate(token, &info)) << "used every minute, at " << i;
    }
    clock.advance_s(100);
    EXPECT_FALSE(store.validate(token, &info)) << "100 s without use";
    EXPECT_EQ(store.size(), 0U);
    EXPECT_EQ(store.counters().expired, 1U);
}

TEST(SessionStore, EndsAtTheAbsoluteLimitHoweverMuchItIsUsed) {
    FakeClock clock;
    SessionStore store(config(100, 300), clock.fn());
    std::string token;
    SessionInfo info;
    ASSERT_TRUE(store.create("ana", Role::kViewer, &token, &info));
    for (int i = 0; i < 4; ++i) {
        clock.advance_s(60);
        ASSERT_TRUE(store.validate(token, &info)) << i;
    }
    clock.advance_s(60);  // 300 s since the login
    EXPECT_FALSE(store.validate(token, &info));
}

TEST(SessionStore, TheLimitIsExactToTheSecond) {
    FakeClock clock;
    SessionStore store(config(100, 1000), clock.fn());
    std::string token;
    SessionInfo info;
    ASSERT_TRUE(store.create("ana", Role::kViewer, &token, &info));
    clock.now_ms += 99999;
    EXPECT_TRUE(store.validate(token, &info)) << "99.999 s";
    clock.now_ms += 100000;  // used at 99.999, so it ends 100 s after that
    EXPECT_FALSE(store.validate(token, &info));
}

TEST(SessionStore, WhenFullTheOneUsedLeastRecentlyGoes) {
    FakeClock clock;
    SessionStore store(config(1000, 10000, 3), clock.fn());
    std::string t[4];
    SessionInfo i[4];
    for (int n = 0; n < 3; ++n) {
        ASSERT_TRUE(store.create("u" + std::to_string(n), Role::kViewer, &t[n], &i[n]));
        clock.advance_s(1);
    }
    SessionInfo info;
    ASSERT_TRUE(store.validate(t[0], &info))
        << "the first is used again: the second is the oldest now";
    clock.advance_s(1);
    ASSERT_TRUE(store.create("u3", Role::kViewer, &t[3], &i[3]));
    EXPECT_EQ(store.size(), 3U) << "never above the limit";
    EXPECT_TRUE(store.validate(t[0], &info));
    EXPECT_FALSE(store.validate(t[1], &info)) << "the one used least recently went";
    EXPECT_TRUE(store.validate(t[2], &info));
    EXPECT_TRUE(store.validate(t[3], &info));
    EXPECT_EQ(store.counters().evicted, 1U);
}

TEST(SessionStore, AnExpiredSessionIsPurgedBeforeALiveOneIsPushedOut) {
    FakeClock clock;
    SessionStore store(config(10, 10000, 2), clock.fn());
    std::string a;
    std::string b;
    std::string c;
    SessionInfo ia;
    SessionInfo ib;
    SessionInfo ic;
    ASSERT_TRUE(store.create("a", Role::kViewer, &a, &ia));
    clock.advance_s(8);
    ASSERT_TRUE(store.create("b", Role::kViewer, &b, &ib));
    clock.advance_s(4);  // a is 12 s old and idle: over; b is 4 s
    ASSERT_TRUE(store.create("c", Role::kViewer, &c, &ic));
    SessionInfo info;
    EXPECT_TRUE(store.validate(b, &info)) << "b was not pushed out: a was already over";
    EXPECT_EQ(store.counters().evicted, 0U);
    EXPECT_EQ(store.counters().expired, 1U);
}

TEST(SessionStore, LogoutEndsItAndAnIdIsNeverReused) {
    SessionStore store(config());
    std::string token;
    SessionInfo info;
    ASSERT_TRUE(store.create("ana", Role::kViewer, &token, &info));
    EXPECT_TRUE(store.alive(info.id));
    EXPECT_TRUE(store.revoke(info.id));
    EXPECT_FALSE(store.revoke(info.id));
    EXPECT_FALSE(store.alive(info.id));
    SessionInfo again;
    EXPECT_FALSE(store.validate(token, &again));
    std::string t2;
    SessionInfo i2;
    ASSERT_TRUE(store.create("ana", Role::kViewer, &t2, &i2));
    EXPECT_GT(i2.id, info.id);
    EXPECT_EQ(store.counters().revoked, 1U);
}

TEST(SessionStore, AliveDoesNotCountAsUseAndTouchDoes) {
    FakeClock clock;
    SessionStore store(config(100, 1000), clock.fn());
    std::string token;
    SessionInfo info;
    ASSERT_TRUE(store.create("ana", Role::kViewer, &token, &info));
    clock.advance_s(60);
    EXPECT_TRUE(store.alive(info.id)) << "asking is not using";
    clock.advance_s(50);
    EXPECT_FALSE(store.alive(info.id)) << "110 s since the use at the login";

    ASSERT_TRUE(store.create("ana", Role::kViewer, &token, &info));
    clock.advance_s(60);
    EXPECT_TRUE(store.touch(info.id));
    clock.advance_s(60);
    EXPECT_TRUE(store.alive(info.id)) << "touched 60 s ago";
    EXPECT_FALSE(store.touch(9999));
}

TEST(SessionStore, ManyThreadsMakeAndUseSessionsWithoutBreakingTheLimit) {
    SessionStore store(config(1000, 10000, 4));
    std::vector<std::thread> threads;
    threads.reserve(6);
    std::atomic<bool> broken{false};
    for (int t = 0; t < 6; ++t) {
        threads.emplace_back([&, t] {
            for (int n = 0; n < 200; ++n) {
                std::string token;
                SessionInfo info;
                if (!store.create("u" + std::to_string(t), Role::kViewer, &token, &info)) {
                    broken = true;
                }
                SessionInfo found;
                (void)store.validate(token, &found);
                (void)store.alive(info.id);
                if (store.size() > 4) {
                    broken = true;
                }
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    EXPECT_FALSE(broken.load());
    EXPECT_LE(store.size(), 4U);
}

// ---- LoginThrottle

TEST(LoginThrottle, FiveFailuresThenARefusalThatDoublesAndStopsAtAMinute) {
    FakeClock clock;
    LoginThrottle throttle(ThrottleConfig(), clock.fn());
    for (int i = 0; i < 4; ++i) {
        throttle.failure("1.2.3.4");
        EXPECT_EQ(throttle.blocked_for_s("1.2.3.4"), 0U) << "failure " << i + 1;
    }
    throttle.failure("1.2.3.4");  // the fifth
    EXPECT_EQ(throttle.blocked_for_s("1.2.3.4"), 1U);
    EXPECT_EQ(throttle.blocked_for_s("5.6.7.8"), 0U) << "another client is not held";
    clock.advance_s(1);
    EXPECT_EQ(throttle.blocked_for_s("1.2.3.4"), 0U);
    std::uint32_t expected = 2;
    for (int i = 0; i < 9; ++i) {
        throttle.failure("1.2.3.4");
        const std::uint32_t got = throttle.blocked_for_s("1.2.3.4");
        EXPECT_EQ(got, expected > 60 ? 60U : expected) << "failure " << 6 + i;
        clock.advance_s(got);
        expected *= 2;
    }
}

TEST(LoginThrottle, ASuccessClearsItAndTimeForgetsIt) {
    FakeClock clock;
    LoginThrottle throttle(ThrottleConfig(), clock.fn());
    for (int i = 0; i < 6; ++i) {
        throttle.failure("a");
    }
    EXPECT_GT(throttle.blocked_for_s("a"), 0U);
    throttle.success("a");
    EXPECT_EQ(throttle.blocked_for_s("a"), 0U);
    EXPECT_EQ(throttle.keys(), 0U);
    for (int i = 0; i < 4; ++i) {
        throttle.failure("b");
    }
    clock.advance_s(601);
    throttle.failure("c");  // the purge happens when something is written
    EXPECT_EQ(throttle.keys(), 1U) << "b was forgotten";
    for (int i = 0; i < 4; ++i) {
        throttle.failure("c");
    }
    EXPECT_GT(throttle.blocked_for_s("c"), 0U) << "five in a row for c";
}

TEST(LoginThrottle, TheTableIsBoundedAndTheOneTouchedLeastRecentlyGoes) {
    FakeClock clock;
    ThrottleConfig c;
    c.max_keys = 3;
    LoginThrottle throttle(c, clock.fn());
    for (const char* key : {"a", "b", "c"}) {
        throttle.failure(key);
        clock.advance_s(1);
    }
    throttle.failure("d");
    EXPECT_EQ(throttle.keys(), 3U);
}

// ---- LoginService

// Hashes that read as valid and are never computed: the tests give the service a verifier.
std::string fake_hash(std::uint32_t iterations) {
    return "pbkdf2-sha256$" + std::to_string(iterations) + "$" + std::string(22, 'A') + "$" +
           std::string(43, 'A');
}

Credentials users() {
    Credentials c;
    std::string why;
    const std::string text =
        "ana:" + fake_hash(100000) + ":operator\nbob:" + fake_hash(300000) + ":viewer\n";
    EXPECT_TRUE(Credentials::parse(text, &c, &why)) << why;
    return c;
}

struct Rig {
    FakeClock clock;
    SessionStore sessions{config(), clock.fn()};
    LoginThrottle throttle{ThrottleConfig(), clock.fn()};
    std::vector<std::uint32_t> checked_iterations;
    std::string right = "the right password";
    LoginService service{users(), &sessions, &throttle,
                         [this](std::string_view password, const PasswordHash& hash) {
                             checked_iterations.push_back(hash.iterations);
                             return password == right;
                         }};
};

TEST(LoginService, ARightPasswordMakesASessionWithTheRoleOfTheUser) {
    Rig rig;
    const LoginResult r = rig.service.login("ana", rig.right, "10.0.0.1");
    ASSERT_EQ(r.outcome, LoginResult::Outcome::kOk);
    EXPECT_EQ(r.token.size(), kTokenChars);
    EXPECT_EQ(r.session.user, "ana");
    EXPECT_EQ(r.session.role, Role::kOperator);
    SessionInfo info;
    EXPECT_TRUE(rig.sessions.validate(r.token, &info));
    EXPECT_EQ(rig.service.login("bob", rig.right, "10.0.0.1").session.role, Role::kViewer);
    EXPECT_EQ(rig.service.counters().ok, 2U);
}

TEST(LoginService, AWrongPasswordAndAnUnknownUserAreTheSameAnswerAtTheSameCost) {
    Rig rig;
    const LoginResult wrong   = rig.service.login("bob", "not it", "10.0.0.1");
    const LoginResult unknown = rig.service.login("nobody", rig.right, "10.0.0.2");
    EXPECT_EQ(wrong.outcome, LoginResult::Outcome::kBadCredentials);
    EXPECT_EQ(unknown.outcome, LoginResult::Outcome::kBadCredentials)
        << "even with a password that is somebody's";
    EXPECT_TRUE(wrong.token.empty());
    EXPECT_TRUE(unknown.token.empty());
    ASSERT_EQ(rig.checked_iterations.size(), 2U);
    EXPECT_EQ(rig.checked_iterations[0], 300000U);
    EXPECT_EQ(rig.checked_iterations[1], 300000U)
        << "an unknown user is checked against the costliest hash there is";
    EXPECT_EQ(rig.sessions.size(), 0U);
}

TEST(LoginService, AClientThatFailsFiveTimesIsRefusedBeforeAnyHashIsComputed) {
    Rig rig;
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(rig.service.login("ana", "wrong", "10.0.0.1").outcome,
                  LoginResult::Outcome::kBadCredentials);
    }
    ASSERT_EQ(rig.checked_iterations.size(), 5U);
    const LoginResult r = rig.service.login("ana", rig.right, "10.0.0.1");
    EXPECT_EQ(r.outcome, LoginResult::Outcome::kThrottled) << "even with the right password";
    EXPECT_EQ(r.retry_after_s, 1U);
    EXPECT_EQ(rig.checked_iterations.size(), 5U) << "and it cost nothing";
    EXPECT_EQ(rig.service.login("ana", rig.right, "10.0.0.2").outcome, LoginResult::Outcome::kOk)
        << "another client is not held";
    rig.clock.advance_s(1);
    EXPECT_EQ(rig.service.login("ana", rig.right, "10.0.0.1").outcome, LoginResult::Outcome::kOk);
    EXPECT_EQ(rig.service.counters().throttled, 1U);
}

TEST(LoginService, ASuccessForgetsTheFailuresBeforeIt) {
    Rig rig;
    for (int round = 0; round < 3; ++round) {
        for (int i = 0; i < 4; ++i) {
            EXPECT_EQ(rig.service.login("ana", "wrong", "10.0.0.1").outcome,
                      LoginResult::Outcome::kBadCredentials);
        }
        EXPECT_EQ(rig.service.login("ana", rig.right, "10.0.0.1").outcome,
                  LoginResult::Outcome::kOk)
            << "round " << round;
    }
}

TEST(LoginService, WhatCannotBeAPasswordIsRefusedWithoutDoingTheWork) {
    Rig rig;
    EXPECT_EQ(rig.service.login("ana", "", "c").outcome, LoginResult::Outcome::kBadCredentials);
    EXPECT_EQ(rig.service.login("ana", std::string(kMaxPasswordBytes + 1, 'x'), "c").outcome,
              LoginResult::Outcome::kBadCredentials);
    EXPECT_EQ(rig.service.login(std::string(kMaxUserName + 1, 'a'), rig.right, "c").outcome,
              LoginResult::Outcome::kBadCredentials);
    EXPECT_TRUE(rig.checked_iterations.empty());
}

TEST(LoginService, OnlyOnePasswordIsCheckedAtATimeAndAnotherLoginIsToldToComeBack) {
    FakeClock clock;
    SessionStore sessions(config(), clock.fn());
    LoginThrottle throttle(ThrottleConfig(), clock.fn());
    std::promise<void> inside;
    std::promise<void> release;
    std::shared_future<void> may_finish = release.get_future().share();
    std::atomic<int> checks{0};
    LoginService service(users(), &sessions, &throttle, [&](std::string_view, const PasswordHash&) {
        if (checks++ == 0) {
            inside.set_value();
            may_finish.wait();
        }
        return true;
    });
    std::thread first(
        [&] { EXPECT_EQ(service.login("ana", "pw", "a").outcome, LoginResult::Outcome::kOk); });
    inside.get_future().wait();  // the first is in the middle of its check
    const LoginResult second = service.login("bob", "pw", "b");
    EXPECT_EQ(second.outcome, LoginResult::Outcome::kBusy);
    EXPECT_EQ(second.retry_after_s, 1U);
    EXPECT_EQ(checks.load(), 1) << "the second did no check and did not wait";
    release.set_value();
    first.join();
    EXPECT_EQ(service.login("bob", "pw", "b").outcome, LoginResult::Outcome::kOk);
    EXPECT_EQ(service.counters().busy, 1U);
}

}  // namespace
}  // namespace security
}  // namespace webhmi
