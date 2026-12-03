// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Reading a configuration: what is accepted, what is refused and how it says so,
// above all for the files a person gets wrong.

#include "webhmi/config/config.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <gtest/gtest.h>

#include "config_test_util.h"

using namespace webhmi::config;  // NOLINT(google-build-using-namespace)
using nlohmann::json;
using webhmi::testing_support::describe;
using webhmi::testing_support::has_problem_at;
using webhmi::testing_support::kCompleteValid;
using webhmi::testing_support::load_file;
using webhmi::testing_support::message_at;
using webhmi::testing_support::with;

namespace {

// What strict_json.h says; a test of the reading must not drift from it.
constexpr int kMaxJsonDepthForTests = 8;

}  // namespace

// ---- what a file means ------------------------------------------------------------

TEST(Config, EverySettingCanBeOverridden) {
    const LoadResult r = load_file(R"({
        "server": { "listen": "127.0.0.2", "port": 1, "allowed_hosts": ["hmi.example", "10.0.0.5"],
                    "trust_forwarded_for": true, "threads": 3, "max_connections": 30,
                    "max_body_bytes": 1000, "read_timeout_ms": 11, "write_timeout_ms": 12,
                    "idle_timeout_ms": 13 },
        "bridge": { "region": "/rt-2", "stale_after_ms": 500 },
        "frontend": { "static_dir": "/srv/web" },
        "auth": { "mode": "none", "anonymous_role": "operator", "session_idle_s": 60,
                  "session_max_s": 600, "max_sessions": 3, "cookie_secure": false,
                  "allowed_origins": ["https://hmi.example", "http://10.0.0.5:8080"] },
        "telemetry": { "rate_hz": 7, "max_websockets": 5, "slow_client": "disconnect",
                       "slow_client_ms": 1234 },
        "resources": { "cpu_affinity": [0, 2], "scheduler": "idle", "nice": 5,
                       "memory_limit_bytes": 134217728 },
        "log": { "level": "debug" }
    })");
    ASSERT_TRUE(r.ok()) << describe(r);
    const Config& c = r.config;
    EXPECT_EQ(c.server.listen, "127.0.0.2");
    EXPECT_EQ(c.server.allowed_hosts, (std::vector<std::string>{"hmi.example", "10.0.0.5"}));
    EXPECT_TRUE(c.server.trust_forwarded_for);
    EXPECT_EQ(c.server.port, 1);
    EXPECT_EQ(c.server.threads, 3U);
    EXPECT_EQ(c.server.max_connections, 30U);
    EXPECT_EQ(c.server.max_body_bytes, 1000U);
    EXPECT_EQ(c.server.read_timeout_ms, 11U);
    EXPECT_EQ(c.server.write_timeout_ms, 12U);
    EXPECT_EQ(c.server.idle_timeout_ms, 13U);
    EXPECT_EQ(c.bridge.region, "/rt-2");
    EXPECT_EQ(c.bridge.stale_after_ms, 500U);
    EXPECT_EQ(c.frontend.static_dir, "/srv/web");
    EXPECT_EQ(c.auth.anonymous_role, "operator");
    EXPECT_EQ(c.auth.session_idle_s, 60U);
    EXPECT_EQ(c.auth.session_max_s, 600U);
    EXPECT_EQ(c.auth.max_sessions, 3U);
    EXPECT_FALSE(c.auth.cookie_secure);
    EXPECT_EQ(c.auth.allowed_origins,
              (std::vector<std::string>{"https://hmi.example", "http://10.0.0.5:8080"}));
    EXPECT_EQ(c.telemetry.rate_hz, 7U);
    EXPECT_EQ(c.telemetry.max_websockets, 5U);
    EXPECT_EQ(c.telemetry.slow_client, SlowClientPolicy::kDisconnect);
    EXPECT_EQ(c.telemetry.slow_client_ms, 1234U);
    EXPECT_EQ(c.resources.cpu_affinity, (std::vector<std::uint32_t>{0, 2}));
    EXPECT_EQ(c.resources.scheduler, SchedulerPolicy::kIdle);
    EXPECT_EQ(c.resources.nice, 5U);
    EXPECT_EQ(c.resources.memory_limit_bytes, 134217728U);
    EXPECT_EQ(c.log.level, LogLevel::kDebug);
}

// ---- the JSON is strict ---------------------------------------------------------------

TEST(ConfigStrict, WhatIsNotJsonIsRefused) {
    const char* const not_json[] = {
        "",
        "   \n\t ",
        "{",
        "}",
        R"({"server":})",
        R"({"server":{})",
        "{'server':{}}",
        "{server:{}}",
        R"({"server":{"port":08080}})",
        R"({"server":{"port":+1}})",
        R"({"server":{"port":.5}})",
        R"({"server":{"port":NaN}})",
        R"({"server":{"port":Infinity}})",
        R"({"a":"unterminated})",
        R"({"a":"bad escape \q"})",
        "{} x",
        "{}{}",
        "{},",
    };
    for (const char* text : not_json) {
        const LoadResult r = load_config(text);
        EXPECT_FALSE(r.ok()) << "'" << text << "'";
        ASSERT_FALSE(r.problems.empty());
        EXPECT_TRUE(r.problems[0].path.empty()) << "a syntax error is about the document";
    }
}

TEST(ConfigStrict, CommentsAndTrailingCommasAreRefusedBecauseJsonHasNeither) {
    EXPECT_FALSE(load_config("// a comment\n{}").ok());
    EXPECT_FALSE(load_config("{ /* a comment */ }").ok());
    EXPECT_FALSE(load_config("{\"log\":{\"level\":\"info\"}} // trailing").ok());
    EXPECT_FALSE(load_config("{\"log\":{\"level\":\"info\",}}").ok())
        << "trailing comma in an object";
    EXPECT_FALSE(load_config(R"({"resources":{"cpu_affinity":[1,2,]}})").ok())
        << "trailing comma in an array";
    EXPECT_FALSE(load_config("{,}").ok());
    EXPECT_NE(format(load_config("{ // c\n}").problems.at(0)).find("not valid JSON"),
              std::string::npos);
}

TEST(ConfigStrict, ASyntaxErrorSaysWhereItIs) {
    const LoadResult r = load_config("{\n  \"server\": {\n    \"port\": ,\n  }\n}");
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.problems[0].message.find("line 3"), std::string::npos) << r.problems[0].message;
}

TEST(ConfigStrict, ADocumentThatIsNotAnObjectIsRefused) {
    for (const char* text : {"[]", "[{}]", "\"shared\"", "3", "true", "null"}) {
        const LoadResult r = load_config(text);
        EXPECT_FALSE(r.ok()) << text;
    }
    EXPECT_NE(describe(load_config("[]")).find("object"), std::string::npos);
}

TEST(ConfigStrict, NullIsRefusedWhereverItIsSoNothingCanQuietlyUnsetASetting) {
    const LoadResult r =
        load_config(R"({"server":{"port":null},"resources":{"cpu_affinity":[1,null]}})");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(has_problem_at(r, "server.port")) << describe(r);
    EXPECT_TRUE(has_problem_at(r, "resources.cpu_affinity[1]")) << describe(r);
    EXPECT_NE(message_at(r, "server.port").find("null"), std::string::npos)
        << "it says what is wrong, not only that something is: " << describe(r);
    EXPECT_FALSE(load_config(R"({"profile":null})").ok());
}

TEST(ConfigStrict, AKeyTwiceInOneObjectIsRefusedAtAnyDepth) {
    const LoadResult top = load_config(R"({"profile":"minimal","profile":"shared"})");
    ASSERT_FALSE(top.ok());
    EXPECT_TRUE(has_problem_at(top, "profile")) << describe(top);
    EXPECT_NE(message_at(top, "profile").find("more than once"), std::string::npos);

    const LoadResult nested = load_config(R"({"server":{"port":1,"threads":2,"port":3}})");
    ASSERT_FALSE(nested.ok());
    EXPECT_TRUE(has_problem_at(nested, "server.port")) << describe(nested);

    // The same key in two different objects is not a repeat.
    EXPECT_TRUE(
        load_file(R"({"server":{"port":1},"bridge":{"region":"/a"},"telemetry":{"rate_hz":1}})")
            .ok());
}

TEST(ConfigStrict, ANumberIsAWholeNumberOrItIsNotAcceptedAsOne) {
    for (const char* value : {"2.0", "2.5", "1e1", "1E2", "-0", "-1", "\"2\"", "true", "[]", "{}",
                              "18446744073709551616", "99999999999999999999"}) {
        const LoadResult r = load_file(with("server", "threads", value));
        ASSERT_FALSE(r.ok()) << value;
        EXPECT_TRUE(has_problem_at(r, "server.threads")) << value << describe(r);
    }
}

TEST(ConfigStrict, TheDepthLimitIsExact) {
    // A document of N levels of {"a": ...}; the reading of the JSON is what is
    // being tested, so the unknown key "a" that the configuration then reports is
    // beside the point: what matters is whether the depth was refused.
    const auto nested = [](int levels) {
        std::string text;
        for (int i = 0; i < levels; ++i) {
            text += R"({"a":)";
        }
        text += "1" + std::string(static_cast<std::size_t>(levels), '}');
        return text;
    };
    EXPECT_EQ(describe(load_config(nested(kMaxJsonDepthForTests))).find("levels deep"),
              std::string::npos);
    EXPECT_NE(describe(load_config(nested(kMaxJsonDepthForTests + 1))).find("levels deep"),
              std::string::npos);
}

TEST(ConfigStrict, NestingBeyondWhatTheFileCanHaveIsRefusedWithoutHarm) {
    std::string deep;
    for (int i = 0; i < 21; ++i) {
        deep += "{\"a\":";
    }
    deep += "1" + std::string(21, '}');
    const LoadResult r = load_config(deep);
    ASSERT_FALSE(r.ok());
    EXPECT_NE(describe(r).find("levels deep"), std::string::npos) << describe(r);

    // 60,000 nested arrays fit in the size limit; they must not exhaust the stack.
    const LoadResult mile = load_config(std::string(60000, '[') + std::string(60000, ']'));
    EXPECT_FALSE(mile.ok());
}

TEST(ConfigStrict, TheSizeIsLimitedBeforeAnythingIsRead) {
    const std::string complete(kCompleteValid);
    const std::string at_the_limit = complete + std::string(kMaxConfigBytes - complete.size(), ' ');
    ASSERT_EQ(at_the_limit.size(), kMaxConfigBytes);
    EXPECT_TRUE(load_config(at_the_limit).ok()) << "exactly at the limit";
    const LoadResult r = load_config(at_the_limit + " ");
    ASSERT_FALSE(r.ok());
    EXPECT_NE(describe(r).find("more than the limit"), std::string::npos);
}

TEST(ConfigStrict, TextThatIsNotUtf8IsRefused) {
    EXPECT_FALSE(load_config("{\"frontend\":{\"static_dir\":\"\xff\xfe\"}}").ok());
    EXPECT_FALSE(load_config("{\"frontend\":{\"static_dir\":\"\xc3\"}}").ok()) << "a cut sequence";
    EXPECT_TRUE(load_file("{\"frontend\":{\"static_dir\":\"/srv/\xc3\xb1\"}}").ok());
}

// ---- keys and types ----------------------------------------------------------------------

TEST(ConfigKeys, AKeyThatIsNotKnownIsAnErrorNamingWhereAndWhatThereIs) {
    const LoadResult r = load_file(R"({"thread":4})");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(has_problem_at(r, "thread"));
    EXPECT_NE(message_at(r, "thread").find("not a known key"), std::string::npos);
    EXPECT_NE(message_at(r, "thread").find("server"), std::string::npos)
        << "the known ones are listed";

    const LoadResult nested = load_file(R"({"server":{"thread":4,"port":9}})");
    ASSERT_FALSE(nested.ok());
    EXPECT_TRUE(has_problem_at(nested, "server.thread"));
    EXPECT_NE(message_at(nested, "server.thread").find("threads"), std::string::npos);
    EXPECT_EQ(nested.problems.size(), 1U) << "the good key beside it is not reported";
}

TEST(ConfigKeys, KeysAreCaseSensitive) {
    EXPECT_FALSE(load_file(R"({"Server":{}})").ok());
    EXPECT_FALSE(load_file(R"({"server":{"Port":1}})").ok());
    EXPECT_FALSE(load_file(R"({"Profile":"minimal"})").ok());
}

TEST(ConfigKeys, ASectionThatIsNotAnObjectIsRefused) {
    for (const char* section :
         {"server", "bridge", "frontend", "auth", "telemetry", "resources", "log"}) {
        const LoadResult r = load_file(std::string("{\"") + section + "\":3}");
        ASSERT_FALSE(r.ok()) << section;
        EXPECT_EQ(message_at(r, section), "must be an object") << describe(r);
    }
}

TEST(ConfigKeys, EverySettingRefusesTheWrongType) {
    struct Case {
        const char* section;
        const char* key;
        const char* wrong;
    };
    const Case cases[] = {
        {"server", "listen", "5"},
        {"server", "port", "\"80\""},
        {"server", "threads", "true"},
        {"server", "max_connections", "[]"},
        {"server", "max_body_bytes", "{}"},
        {"server", "read_timeout_ms", "1.5"},
        {"server", "write_timeout_ms", "\"x\""},
        {"server", "idle_timeout_ms", "-1"},
        {"server", "allowed_hosts", "\"localhost\""},
        {"server", "allowed_hosts", "[1]"},
        {"server", "trust_forwarded_for", "\"yes\""},
        {"server", "trust_forwarded_for", "0"},
        {"bridge", "region", "1"},
        {"bridge", "stale_after_ms", "\"1\""},
        {"frontend", "static_dir", "[]"},
        {"auth", "mode", "0"},
        {"auth", "credentials_file", "1"},
        {"auth", "anonymous_role", "true"},
        {"auth", "session_idle_s", "\"900\""},
        {"auth", "session_max_s", "1.5"},
        {"auth", "max_sessions", "-1"},
        {"auth", "cookie_secure", "\"yes\""},
        {"auth", "cookie_secure", "1"},
        {"auth", "allowed_origins", "\"http://a\""},
        {"auth", "allowed_origins", "[1]"},
        {"telemetry", "rate_hz", "\"10\""},
        {"telemetry", "max_websockets", "false"},
        {"telemetry", "slow_client_ms", "\"soon\""},
        {"telemetry", "slow_client", "3"},
        {"resources", "cpu_affinity", "3"},
        {"resources", "cpu_affinity", "[\"0\"]"},
        {"resources", "scheduler", "1"},
        {"resources", "nice", "\"10\""},
        {"resources", "memory_limit_bytes", "1.5"},
        {"log", "level", "3"},
    };
    for (const Case& c : cases) {
        const LoadResult r = load_file(with(c.section, c.key, c.wrong));
        ASSERT_FALSE(r.ok()) << c.section << "." << c.key << " = " << c.wrong;
        EXPECT_FALSE(r.problems.empty());
        EXPECT_EQ(r.problems[0].path.rfind(std::string(c.section) + "." + c.key, 0), 0U)
            << describe(r);
    }
}

TEST(ConfigKeys, TheEnumsNameWhatIsAllowed) {
    const LoadResult sched = load_file(with("resources", "scheduler", "\"fifo\""));
    ASSERT_FALSE(sched.ok());
    EXPECT_NE(message_at(sched, "resources.scheduler").find("other, batch, idle"),
              std::string::npos);
    EXPECT_NE(message_at(sched, "resources.scheduler").find("real-time"), std::string::npos)
        << "and says why there is no real-time policy";
    for (const char* policy : {"rr", "realtime", "Other", ""}) {
        EXPECT_FALSE(
            load_file(with("resources", "scheduler", std::string("\"") + policy + "\"")).ok())
            << policy;
    }

    EXPECT_FALSE(load_file(with("log", "level", "\"trace\"")).ok());
    EXPECT_FALSE(load_file(with("log", "level", "\"INFO\"")).ok());
    for (const char* level : {"error", "warn", "info", "debug"}) {
        EXPECT_TRUE(load_file(with("log", "level", std::string("\"") + level + "\"")).ok())
            << level;
    }
}

// ---- ranges: each at both edges ------------------------------------------------------------

namespace {

struct Edge {
    const char* section;
    const char* key;
    const char* lowest_ok;
    const char* below;  // nullptr: nothing below is expressible
    const char* highest_ok;
    const char* above;
};

}  // namespace

TEST(ConfigRanges, EachNumberIsAcceptedAtItsEdgesAndRefusedJustBeyond) {
    const Edge edges[] = {
        {"server", "port", "0", nullptr, "65535", "65536"},
        {"server", "threads", "1", "0", "64", "65"},
        {"server", "max_connections", "16", "0", "1024", "1025"},
        {"server", "max_body_bytes", "0", nullptr, "16777216", "16777217"},
        {"server", "read_timeout_ms", "1", "0", "600000", "600001"},
        {"server", "write_timeout_ms", "1", "0", "600000", "600001"},
        {"server", "idle_timeout_ms", "0", nullptr, "600000", "600001"},
        {"bridge", "stale_after_ms", "1", "0", "86400000", "86400001"},
        {"telemetry", "rate_hz", "0", nullptr, "1000", "1001"},
        {"telemetry", "max_websockets", "0", nullptr, "16", "1025"},
        {"telemetry", "slow_client_ms", "100", "99", "600000", "600001"},
        {"resources", "nice", "0", nullptr, "19", "20"},
    };
    // Over the baseline, which has room on every side (threads 4, 64 connections,
    // 16 WebSockets), so that only the setting under test is at its edge and none
    // of the constraints between settings gets in the way.
    const auto file = [](const Edge& e, const char* value) {
        return with(e.section, e.key, value);
    };
    for (const Edge& e : edges) {
        const std::string name = std::string(e.section) + "." + e.key;
        EXPECT_TRUE(load_file(file(e, e.lowest_ok)).ok()) << name << " = " << e.lowest_ok;
        EXPECT_TRUE(load_file(file(e, e.highest_ok)).ok()) << name << " = " << e.highest_ok;
        if (e.below != nullptr) {
            const LoadResult r = load_file(file(e, e.below));
            EXPECT_TRUE(has_problem_at(r, name)) << name << " = " << e.below << describe(r);
        }
        const LoadResult r = load_file(file(e, e.above));
        EXPECT_TRUE(has_problem_at(r, name)) << name << " = " << e.above << describe(r);
    }
}

TEST(ConfigRanges, TheSmallestServerThereIsIsAllowed) {
    const LoadResult r = load_file(
        R"({"server":{"threads":1,"max_connections":1},"telemetry":{"max_websockets":0}})");
    EXPECT_TRUE(r.ok()) << describe(r);
}

TEST(ConfigRanges, TheMessageSaysTheRangeAndTheValue) {
    const LoadResult r = load_file(with("server", "threads", "65"));
    EXPECT_EQ(message_at(r, "server.threads"), "must be from 1 to 64, not 65");
    EXPECT_EQ(format(r.problems.at(0)), "server.threads: must be from 1 to 64, not 65");
}

TEST(ConfigRanges, ANumberTooBigForTheFieldIsNotANumberForIt) {
    const LoadResult r = load_file(with("server", "port", "4294967296"));
    ASSERT_FALSE(r.ok());
    EXPECT_NE(message_at(r, "server.port").find("whole number from 0 to 65535"), std::string::npos)
        << describe(r);
}

TEST(ConfigRanges, TheMemoryLimitIsNoneOrEnoughForTheStacksOfTheThreadsItAppliesTo) {
    const std::uint64_t mib = 1024ULL * 1024;
    const std::uint64_t max = 64ULL * 1024 * mib;
    EXPECT_TRUE(load_file(with("resources", "memory_limit_bytes", "0")).ok());
    EXPECT_TRUE(load_file(with("resources", "memory_limit_bytes", std::to_string(max))).ok());
    EXPECT_FALSE(load_file(with("resources", "memory_limit_bytes", std::to_string(max + 1))).ok());
    EXPECT_FALSE(load_file(with("resources", "memory_limit_bytes", "1")).ok());

    // The floor is the stack of each serving thread, of each WebSocket connection admitted (they
    // hold a thread each), of the listening one, of the telemetry pump and of the main one, 8 MiB
    // each, and 8 MiB for the heap: (threads + max_websockets + 3) * 8 + 8.
    for (const std::uint32_t threads : {1U, 2U, 4U, 16U}) {
        for (const std::uint32_t websockets : {0U, 1U, 16U}) {
            const std::uint64_t floor =
                (std::uint64_t{threads} + websockets + 3) * 8 * mib + 8 * mib;
            const std::string files =
                R"("max_connections":64,"threads":)" + std::to_string(threads);
            const auto file = [&](std::uint64_t limit) {
                return R"({"server":{)" + files + R"(},"telemetry":{"max_websockets":)" +
                       std::to_string(websockets) + R"(},"resources":{"memory_limit_bytes":)" +
                       std::to_string(limit) + "}}";
            };
            EXPECT_TRUE(load_file(file(floor)).ok())
                << threads << " threads, " << websockets << " WebSockets, at the floor";
            const LoadResult below = load_file(file(floor - 1));
            EXPECT_TRUE(has_problem_at(below, "resources.memory_limit_bytes"))
                << threads << " threads, " << websockets << " WebSockets, one byte below the floor";
            EXPECT_NE(message_at(below, "resources.memory_limit_bytes").find(std::to_string(floor)),
                      std::string::npos)
                << "and the message says the floor: "
                << message_at(below, "resources.memory_limit_bytes");
        }
    }
}

TEST(ConfigRanges, TheSlowClientPolicyIsOneOfTheTwoAndNothingElse) {
    for (const char* ok : {"drop", "disconnect"}) {
        EXPECT_TRUE(load_file(std::string(R"({"telemetry":{"slow_client":")") + ok + "\"}}").ok())
            << ok;
    }
    for (const char* bad : {"ignore", "", "Drop", "disconnect "}) {
        const LoadResult result =
            load_file(std::string(R"({"telemetry":{"slow_client":")") + bad + "\"}}");
        EXPECT_TRUE(has_problem_at(result, "telemetry.slow_client")) << '"' << bad << '"';
    }
}

TEST(ConfigRanges, TheCpuListHasNoDuplicatesAndNothingBeyondTheLimit) {
    EXPECT_TRUE(load_file(with("resources", "cpu_affinity", "[0,1,1023]")).ok());
    const LoadResult dup = load_file(with("resources", "cpu_affinity", "[1,2,1]"));
    ASSERT_FALSE(dup.ok());
    EXPECT_TRUE(has_problem_at(dup, "resources.cpu_affinity[2]")) << describe(dup);
    EXPECT_NE(message_at(dup, "resources.cpu_affinity[2]").find("twice"), std::string::npos);

    const LoadResult big = load_file(with("resources", "cpu_affinity", "[1024]"));
    EXPECT_TRUE(has_problem_at(big, "resources.cpu_affinity[0]")) << describe(big);
    EXPECT_FALSE(load_file(with("resources", "cpu_affinity", "[-1]")).ok());
    EXPECT_FALSE(load_file(with("resources", "cpu_affinity", "[1.5]")).ok());
}

TEST(ConfigRanges, TheStringsAreChecked) {
    EXPECT_FALSE(load_file(with("server", "listen", "\"\"")).ok());
    EXPECT_TRUE(load_file(with("server", "listen", "\"::1\"")).ok());
    EXPECT_TRUE(load_file(with("server", "listen", "\"localhost\"")).ok());
    EXPECT_FALSE(load_file(with("server", "listen", "\"" + std::string(256, 'a') + "\"")).ok());
    EXPECT_FALSE(load_file(with("server", "listen", "\"a\\u0000b\"")).ok()) << "a NUL";

    for (const char* region : {"", "webhmi", "/", "/a/b", "/a b", "/..", "/\\u00e9"}) {
        EXPECT_FALSE(load_file(with("bridge", "region", std::string("\"") + region + "\"")).ok())
            << "'" << region << "'";
    }
    EXPECT_TRUE(load_file(with("bridge", "region", "\"/rt.side-2_x\"")).ok());

    EXPECT_TRUE(load_file(with("frontend", "static_dir", "\"\"")).ok()) << "empty: no front end";
    EXPECT_FALSE(
        load_file(with("frontend", "static_dir", "\"" + std::string(4097, 'a') + "\"")).ok());
    EXPECT_FALSE(load_file(with("frontend", "static_dir", "\"a\\u0000b\"")).ok());

    for (const char* mode : {"", "None", "has space", "x;y", "tls/1"}) {
        EXPECT_FALSE(load_file(with("auth", "mode", std::string("\"") + mode + "\"")).ok())
            << "'" << mode << "'";
    }
    EXPECT_TRUE(load_file(with("auth", "mode", "\"basic-2\"")).ok())
        << "a name is a name: whether that mode exists is for the daemon to say at start-up";
}

TEST(ConfigServerExposure, ASeverThatIsNotOnTheLoopbackNamesItsHostsAndAsksForALogin) {
    const std::string users = R"("mode":"password","credentials_file":"/etc/webhmi/users")";
    for (const char* listen : {"127.0.0.1", "127.9.9.9", "::1", "localhost", "LocalHost"}) {
        EXPECT_TRUE(load_file(with("server", "listen", std::string("\"") + listen + "\"")).ok())
            << listen << " needs no hosts and no login";
    }
    for (const char* listen : {"0.0.0.0", "::", "10.1.2.3", "192.168.0.7", "hmi.example",
                               "128.0.0.1", "localhost.example", "::ffff:10.0.0.1"}) {
        const std::string server = std::string(R"("listen":")") + listen + "\"";
        const LoadResult open    = load_file(R"({"server":{)" + server + "}}");
        ASSERT_FALSE(open.ok()) << listen;
        EXPECT_TRUE(has_problem_at(open, "server.allowed_hosts")) << describe(open);
        EXPECT_TRUE(has_problem_at(open, "auth.mode")) << describe(open);

        const LoadResult no_login =
            load_file(R"({"server":{)" + server + R"(,"allowed_hosts":["hmi.example"]}})");
        EXPECT_FALSE(no_login.ok()) << listen << ": mode none, exposed";
        EXPECT_TRUE(has_problem_at(no_login, "auth.mode")) << describe(no_login);
        EXPECT_FALSE(has_problem_at(no_login, "server.allowed_hosts")) << describe(no_login);

        std::string no_hosts_doc = R"({"server":{)" + server;
        no_hosts_doc += R"(},"auth":{)";
        no_hosts_doc += users;
        no_hosts_doc += "}}";
        const LoadResult no_hosts = load_file(no_hosts_doc);
        EXPECT_FALSE(no_hosts.ok()) << listen << ": nobody says which names are served";
        EXPECT_TRUE(has_problem_at(no_hosts, "server.allowed_hosts")) << describe(no_hosts);
        EXPECT_FALSE(has_problem_at(no_hosts, "auth.mode")) << describe(no_hosts);

        std::string both_doc = R"({"server":{)" + server;
        both_doc += R"(,"allowed_hosts":["hmi.example"]},"auth":{)";
        both_doc += users;
        both_doc += "}}";
        const LoadResult both = load_file(both_doc);
        EXPECT_TRUE(both.ok()) << listen << describe(both);
    }
}

TEST(ConfigServerExposure, AHostIsALowerCaseNameOrAnAddressWithoutAPort) {
    for (const char* host : {"hmi", "hmi.example", "10.0.0.5", "::1", "fe80::1", "a-b.c", "x1"}) {
        EXPECT_TRUE(
            load_file(with("server", "allowed_hosts", std::string("[\"") + host + "\"]")).ok())
            << host;
    }
    for (const char* host : {"", "HMI", "hmi:8080", "[::1]", "hmi.example/", "hmi example", ".hmi",
                             "hmi.", "-hmi", "a..b", "http://hmi", "hm\\u00e9", "::FFFF:1.2.3.4"}) {
        const LoadResult r =
            load_file(with("server", "allowed_hosts", std::string("[\"") + host + "\"]"));
        EXPECT_FALSE(r.ok()) << "'" << host << "'";
        EXPECT_TRUE(has_problem_at(r, "server.allowed_hosts[0]")) << describe(r);
    }
    std::string many = "[";
    for (int i = 0; i < 17; ++i) {
        many += std::string(i == 0 ? "" : ",") + "\"h" + std::to_string(i) + "\"";
    }
    EXPECT_FALSE(load_file(with("server", "allowed_hosts", many + "]")).ok()) << "17 names";
}

TEST(ConfigAuth, PasswordModeNeedsItsFileAndTheOtherModesDoNotTakeOne) {
    EXPECT_TRUE(
        load_file(R"({"auth":{"mode":"password","credentials_file":"/etc/webhmi/users"}})").ok());
    const LoadResult none = load_file(R"({"auth":{"mode":"password"}})");
    ASSERT_FALSE(none.ok());
    EXPECT_TRUE(has_problem_at(none, "auth.credentials_file")) << describe(none);

    const LoadResult extra = load_file(R"({"auth":{"mode":"none","credentials_file":"/x"}})");
    ASSERT_FALSE(extra.ok()) << "a file that is ignored is a protection that is not there";
    EXPECT_TRUE(has_problem_at(extra, "auth.credentials_file")) << describe(extra);

    EXPECT_FALSE(
        load_file(with("auth", "credentials_file", "\"" + std::string(4097, 'a') + "\"")).ok());
}

TEST(ConfigAuth, TheAnonymousRoleIsOneOfTheTwoAndIsForModeNoneOnly) {
    for (const char* role : {"viewer", "operator"}) {
        EXPECT_TRUE(load_file(with("auth", "anonymous_role", std::string("\"") + role + "\"")).ok())
            << role;
    }
    for (const char* role : {"", "Viewer", "admin", "operator ", "root"}) {
        const LoadResult r =
            load_file(with("auth", "anonymous_role", std::string("\"") + role + "\""));
        EXPECT_FALSE(r.ok()) << "'" << role << "'";
        EXPECT_TRUE(has_problem_at(r, "auth.anonymous_role")) << describe(r);
    }
    const LoadResult both = load_file(
        R"({"auth":{"mode":"password","credentials_file":"/x","anonymous_role":"operator"}})");
    ASSERT_FALSE(both.ok()) << "with a login nobody is anonymous";
    EXPECT_TRUE(has_problem_at(both, "auth.anonymous_role")) << describe(both);
}

TEST(ConfigAuth, TheSessionLimitsAreAcceptedAtTheirEdgesAndRefusedJustBeyond) {
    struct Edge {
        const char* key;
        std::uint64_t low;
        std::uint64_t high;
    };
    for (const Edge& e : {Edge{"session_idle_s", 10, 86400}, Edge{"session_max_s", 60, 604800},
                          Edge{"max_sessions", 1, 64}}) {
        // The idle time may not exceed the whole lifetime, so each is moved with the other out of
        // the way: the idle time up to a day with a week to live, the lifetime down to a minute
        // with ten seconds of idleness.
        const auto doc = [&](std::uint64_t value) {
            json auth   = {{"session_idle_s", 10}, {"session_max_s", 604800}};
            auth[e.key] = value;
            return json{{"auth", auth}}.dump();
        };
        for (const std::uint64_t ok : {e.low, e.high}) {
            EXPECT_TRUE(load_file(doc(ok)).ok()) << doc(ok) << describe(load_file(doc(ok)));
        }
        for (const std::uint64_t bad : {e.low - 1, e.high + 1}) {
            EXPECT_FALSE(load_file(doc(bad)).ok()) << doc(bad);
        }
    }
    const LoadResult longer = load_file(R"({"auth":{"session_idle_s":3600,"session_max_s":600}})");
    ASSERT_FALSE(longer.ok()) << "an idle limit longer than the whole session never applies";
    EXPECT_TRUE(has_problem_at(longer, "auth.session_idle_s")) << describe(longer);
    EXPECT_TRUE(load_file(R"({"auth":{"session_idle_s":600,"session_max_s":600}})").ok());
}

TEST(ConfigAuth, AnAllowedOriginIsAnOriginAndNothingMore) {
    for (const char* origin :
         {"http://localhost", "https://hmi.example", "http://10.0.0.5:8080", "https://[::1]:8443",
          "http://x:8080", "https://x:80", "http://x:443"}) {
        EXPECT_TRUE(
            load_file(with("auth", "allowed_origins", std::string("[\"") + origin + "\"]")).ok())
            << origin;
    }
    for (const char* origin :
         {"", "hmi.example", "ftp://x", "http://", "http://x/", "http://x/path", "http://x?q=1",
          "http://x#f", "http://user@x", "http://x y", "HTTP://x", "null", "*", "http://x:99999",
          "http://x:"}) {
        const LoadResult r =
            load_file(with("auth", "allowed_origins", std::string("[\"") + origin + "\"]"));
        EXPECT_FALSE(r.ok()) << "'" << origin << "'";
        EXPECT_TRUE(has_problem_at(r, "auth.allowed_origins[0]")) << describe(r);
    }
    std::string many = "[";
    for (int i = 0; i < 17; ++i) {
        many += std::string(i == 0 ? "" : ",") + "\"http://h" + std::to_string(i) + "\"";
    }
    EXPECT_FALSE(load_file(with("auth", "allowed_origins", many + "]")).ok()) << "17 origins";
}

TEST(ConfigRanges, TheSettingsAreChecked_AgainstEachOther) {
    const LoadResult threads = load_file(R"({"server":{"threads":8,"max_connections":4}})");
    ASSERT_FALSE(threads.ok());
    EXPECT_TRUE(has_problem_at(threads, "server.threads")) << describe(threads);
    EXPECT_NE(message_at(threads, "server.threads").find("max_connections (4)"), std::string::npos);

    const LoadResult sockets =
        load_file(R"({"server":{"max_connections":4},"telemetry":{"max_websockets":5}})");
    ASSERT_FALSE(sockets.ok());
    EXPECT_TRUE(has_problem_at(sockets, "telemetry.max_websockets")) << describe(sockets);

    EXPECT_TRUE(
        load_file(
            R"({"server":{"threads":2,"max_connections":2},"telemetry":{"max_websockets":2}})")
            .ok())
        << "equal is allowed";
}

// ---- diagnostics
// ---------------------------------------------------------------------------------

TEST(ConfigDiagnostics, EveryProblemIsReportedAtOnceInAStableOrder) {
    const LoadResult r = load_file(R"({
        "telemetry": { "rate_hz": 5000 },
        "server": { "threads": 0, "port": "80", "bogus": 1 },
        "log": { "level": "loud" },
        "extra": true
    })");
    ASSERT_FALSE(r.ok());
    // Types and keys first: a value that is not a number is not also out of range.
    EXPECT_TRUE(has_problem_at(r, "server.port"));
    EXPECT_TRUE(has_problem_at(r, "server.bogus"));
    EXPECT_TRUE(has_problem_at(r, "log.level"));
    EXPECT_TRUE(has_problem_at(r, "extra"));
    std::vector<std::string> paths;
    paths.reserve(r.problems.size());
    for (const Diagnostic& d : r.problems) {
        paths.push_back(d.path);
    }
    EXPECT_TRUE(std::is_sorted(paths.begin(), paths.end())) << describe(r);

    // A value of the wrong type is reported as that, and not also as out of range
    // because it was left as nothing.
    const LoadResult typed = load_file(R"({"server":{"threads":"many","max_connections":"lots"}})");
    ASSERT_FALSE(typed.ok());
    EXPECT_EQ(typed.problems.size(), 2U) << describe(typed);
    EXPECT_NE(message_at(typed, "server.threads").find("whole number"), std::string::npos);

    // Fixing those shows the range problems, which were not reported before them.
    const LoadResult second = load_file(R"({
        "telemetry": { "rate_hz": 5000 },
        "server": { "threads": 0 }
    })");
    EXPECT_TRUE(has_problem_at(second, "server.threads"));
    EXPECT_TRUE(has_problem_at(second, "telemetry.rate_hz"));
    EXPECT_EQ(second.problems.size(), 2U);
}

TEST(ConfigDiagnostics, TheSameFileGivesTheSameProblemsEveryTime) {
    const std::string text =
        R"({"server":{"threads":0,"port":70000,"max_connections":0},"log":{"level":"x"}})";
    const LoadResult a = load_file(text);
    const LoadResult b = load_file(text);
    EXPECT_EQ(describe(a), describe(b));
    EXPECT_FALSE(a.ok());
}

TEST(ConfigDiagnostics, FormatPutsThePathFirstAndOmitsItForTheDocument) {
    EXPECT_EQ(format(Diagnostic{"server.port", "must be a number"}),
              "server.port: must be a number");
    EXPECT_EQ(format(Diagnostic{"", "the configuration is empty"}), "the configuration is empty");
}

// ---- the value, built by hand, and written out
// ------------------------------------------------------

TEST(ConfigValue, ADefaultConstructedConfigIsNotValidAndSaysSoEverywhere) {
    const std::vector<Diagnostic> problems = validate(Config());
    EXPECT_GT(problems.size(), 5U);
    bool threads = false;
    for (const Diagnostic& d : problems) {
        threads = threads || d.path == "server.threads";
    }
    EXPECT_TRUE(threads) << "nothing has a default of its own in code";
}

TEST(ConfigValue, ALoadedConfigValidatesAndAHandChangedOneIsChecked) {
    Config c = load_file("{}").config;
    EXPECT_TRUE(validate(c).empty());
    c.server.threads         = 100;
    c.resources.cpu_affinity = {1, 1};
    const auto problems      = validate(c);
    EXPECT_GE(problems.size(), 2U);
}

TEST(ConfigValue, ToJsonIsCanonicalAndRoundTrips) {
    for (const char* text : {"{}", R"({"server":{"port":9}})",
                             R"({"resources":{"cpu_affinity":[3,1,2],"scheduler":"batch"}})"}) {
        const LoadResult first = load_file(text);
        ASSERT_TRUE(first.ok()) << text << describe(first);
        const std::string written = to_json(first.config);
        const LoadResult again    = load_config(written);
        ASSERT_TRUE(again.ok()) << written << describe(again);
        EXPECT_EQ(to_json(again.config), written) << "load(write(c)) is c";
        EXPECT_EQ(written.back(), '\n');
        EXPECT_EQ(written.find('\t'), std::string::npos);
    }
}

TEST(ConfigValue, ToJsonKeepsTheOrderOfTheListsAndSortsTheKeys) {
    const LoadResult r = load_file(with("resources", "cpu_affinity", "[3,1,2]"));
    ASSERT_TRUE(r.ok());
    const std::string out = to_json(r.config);
    EXPECT_NE(out.find("3,\n      1,\n      2"), std::string::npos) << "a list is as it was given";
    EXPECT_LT(out.find("\"auth\""), out.find("\"bridge\""));
    EXPECT_LT(out.find("\"bridge\""), out.find("\"frontend\""));
    EXPECT_LT(out.find("\"log\""), out.find("\"server\""));
}

TEST(ConfigValue, TheNamesOfThePoliciesAreWhatTheFileSays) {
    EXPECT_STREQ(to_string(SchedulerPolicy::kOther), "other");
    EXPECT_STREQ(to_string(SchedulerPolicy::kBatch), "batch");
    EXPECT_STREQ(to_string(SchedulerPolicy::kIdle), "idle");
    EXPECT_STREQ(to_string(LogLevel::kError), "error");
    EXPECT_STREQ(to_string(LogLevel::kWarn), "warn");
    EXPECT_STREQ(to_string(LogLevel::kInfo), "info");
    EXPECT_STREQ(to_string(LogLevel::kDebug), "debug");
}
