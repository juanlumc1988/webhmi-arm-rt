// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/api/command_routes.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "http_test_util.h"
#include "webhmi/api/bridge_reader.h"
#include "webhmi/api/fake_bridge.h"
#include "webhmi/audit/audit_log.h"
#include "webhmi/bridge/command_channel.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

using namespace webhmi::api;  // NOLINT(google-build-using-namespace)
using nlohmann::json;
using webhmi::audit::CommandAudit;
using webhmi::audit::ICommandSink;
using webhmi::bridge::CommandType;
using webhmi::http::Method;
using webhmi::http::Request;
using webhmi::http::Response;
using webhmi::http::Router;
using webhmi::testing_support::header_of;

namespace {

constexpr std::uint64_t kSecond = 1000000000ULL;

class RecordingSink final : public ICommandSink {
public:
    void record_command(const CommandAudit& command) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        commands_.push_back(command);
    }
    std::vector<CommandAudit> commands() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return commands_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<CommandAudit> commands_;
};

class ApiCommands : public ::testing::Test {
protected:
    void SetUp() override {
        bridge_.set(live(10 * 1000000ULL));
        ASSERT_TRUE(register_command_routes(&router_, &bridge_, &bridge_, config_, &sink_));
    }

    // An RT side that is up and published a status `age_ns` ago.
    static BridgeSnapshot live(std::uint64_t age_ns) {
        BridgeSnapshot s;
        s.connected           = true;
        s.has_status          = true;
        s.read_at_ns          = 100 * kSecond;
        s.status.timestamp_ns = s.read_at_ns - age_ns;
        return s;
    }

    Response post(const std::string& body) const {
        Request r;
        r.method                 = Method::kPost;
        r.path                   = "/api/v1/commands";
        r.body                   = body;
        r.remote_address         = "10.0.0.7";
        r.identity.authenticated = true;
        r.identity.user          = "ana";
        return router_.dispatch(r);
    }

    static std::string code_of(const Response& r) {
        return json::parse(r.body).at("error").at("code").get<std::string>();
    }

    CommandRoutesConfig config_;  // stale after 1000 ms
    FakeBridge bridge_;
    RecordingSink sink_;
    Router router_;
};

}  // namespace

TEST_F(ApiCommands, AValidCommandIsQueuedAndTheAnswerHasItsId) {
    const Response r = post(R"({"type":"set_mode","argument":2})");
    EXPECT_EQ(r.status, 202);
    EXPECT_EQ(json::parse(r.body).at("id"), 1);
    EXPECT_EQ(header_of(r, "Cache-Control"), "no-store");

    ASSERT_EQ(bridge_.sent_commands().size(), 1U);
    EXPECT_EQ(bridge_.sent_commands()[0].type, CommandType::kSetMode);
    EXPECT_EQ(bridge_.sent_commands()[0].argument, 2);
}

TEST_F(ApiCommands, EveryTypeOfTheContractCanBeSentAndTheArgumentIsOptional) {
    EXPECT_EQ(post(R"({"type":"nop"})").status, 202);
    EXPECT_EQ(post(R"({"type":"nop","argument":0})").status, 202);
    EXPECT_EQ(post(R"({"type":"reset_counters"})").status, 202);
    EXPECT_EQ(post(R"({"type":"set_mode","argument":0})").status, 202);
    EXPECT_EQ(post(R"({"type":"set_mode","argument":3})").status, 202);
    EXPECT_EQ(bridge_.sent_commands().size(), 5U);
}

TEST_F(ApiCommands, TheIdsOfTheCommandsAreTheOnesTheBridgeGave) {
    EXPECT_EQ(json::parse(post(R"({"type":"nop"})").body).at("id"), 1);
    EXPECT_EQ(json::parse(post(R"({"type":"nop"})").body).at("id"), 2);
}

TEST_F(ApiCommands, WhatTheContractDoesNotAcceptIsRefusedAndNothingIsSent) {
    const char* const bodies[] = {
        R"({"type":"set_mode","argument":4})",        // above kMaxMode
        R"({"type":"set_mode","argument":-1})",       // below 0
        R"({"type":"nop","argument":1})",             // nop has no argument
        R"({"type":"reset_counters","argument":7})",  // neither has this
        R"({"type":"set_mode","argument":9223372036854775807})",
        R"({"type":"set_mode","argument":-9223372036854775808})",
    };
    for (const char* body : bodies) {
        const Response r = post(body);
        EXPECT_EQ(r.status, 400) << body;
        EXPECT_EQ(code_of(r), "invalid_command") << body;
    }
    EXPECT_TRUE(bridge_.sent_commands().empty());
}

TEST_F(ApiCommands, ABodyThatIsNotACommandIsRefusedWithTheReason) {
    const char* const bodies[] = {
        "",
        "not json",
        "[]",
        "null",
        "7",
        R"("set_mode")",
        "{}",
        R"({"argument":1})",
        R"({"type":5})",
        R"({"type":null})",
        R"({"type":"reboot"})",
        R"({"type":"SET_MODE","argument":1})",
        R"({"type":"set_mode","argument":"1"})",
        R"({"type":"set_mode","argument":1.0})",
        R"({"type":"set_mode","argument":1.5})",
        R"({"type":"set_mode","argument":true})",
        R"({"type":"set_mode","argument":null})",
        R"({"type":"set_mode","argument":[1]})",
        R"({"type":"set_mode","argument":18446744073709551615})",
        R"({"type":"set_mode","argument":1,"id":9})",
        R"({"type":"set_mode","argument":1,"extra":"x"})",
        R"({"type":"nop"} trailing)",
    };
    for (const char* body : bodies) {
        const Response r = post(body);
        EXPECT_EQ(r.status, 400) << body;
        EXPECT_EQ(code_of(r), "invalid_command") << body;
        EXPECT_FALSE(json::parse(r.body).at("error").at("message").get<std::string>().empty());
    }
    EXPECT_TRUE(bridge_.sent_commands().empty());
}

TEST_F(ApiCommands, ADuplicateKeyTakesTheLastAsJsonDoes) {
    // The parser is the library's; this pins that what is sent is one command and what was read.
    const Response r = post(R"({"type":"set_mode","argument":1,"argument":2})");
    ASSERT_EQ(r.status, 202);
    EXPECT_EQ(bridge_.sent_commands()[0].argument, 2);
}

TEST_F(ApiCommands, AnUnknownKeyIsNamedButNotEchoedBeyondALimit) {  // 200 bytes fit the body limit
    const std::string key(200, 'k');
    const Response r = post(R"({"type":"nop",")" + key + R"(":1})");
    EXPECT_EQ(r.status, 400);
    EXPECT_LT(r.body.size(), 300U);
}

TEST_F(ApiCommands, ABodyOverTheLimitIsRefusedBeforeItIsRead) {
    const std::string big =
        R"({"type":"nop","argument":0,"pad":")" + std::string(kMaxCommandBody, 'x') + "\"}";
    const Response r = post(big);
    EXPECT_EQ(r.status, 413);
    EXPECT_EQ(code_of(r), "payload_too_large");
    // The limit itself is a body that is let through to be judged.
    std::string at_limit = R"({"type":"nop"})";
    at_limit.append(kMaxCommandBody - at_limit.size(), ' ');
    EXPECT_EQ(at_limit.size(), kMaxCommandBody);
    EXPECT_EQ(post(at_limit).status, 202);
}

TEST_F(ApiCommands, WithNoRtSideThereIsNoCommandAndNothingIsQueued) {
    const BridgeSnapshot gone{};  // not connected
    bridge_.set(gone);
    const Response r = post(R"({"type":"nop"})");
    EXPECT_EQ(r.status, 503);
    EXPECT_EQ(code_of(r), "rt_unavailable");
    EXPECT_EQ(header_of(r, "Retry-After"), "1");
    EXPECT_TRUE(bridge_.sent_commands().empty());
}

TEST_F(ApiCommands, ARegionThatNothingHasPublishedToIsNotAnRtSideThatCanBeTold) {
    BridgeSnapshot s;
    s.connected  = true;
    s.has_status = false;
    bridge_.set(s);
    EXPECT_EQ(post(R"({"type":"nop"})").status, 503);
    EXPECT_TRUE(bridge_.sent_commands().empty());
}

TEST_F(ApiCommands, AStatusThatIsStaleIsAnRtSideThatIsNotRunning) {
    bridge_.set(live(1000 * 1000000ULL));  // exactly the limit: still current
    EXPECT_EQ(post(R"({"type":"nop"})").status, 202);
    bridge_.set(live(1001 * 1000000ULL));
    const Response r = post(R"({"type":"nop"})");
    EXPECT_EQ(r.status, 503);
    EXPECT_EQ(code_of(r), "rt_unavailable");
    EXPECT_EQ(bridge_.sent_commands().size(), 1U);
}

TEST_F(ApiCommands, AFullQueueSaysToTryAgainSoon) {
    bridge_.set_command_outcome(CommandOutcome::kQueueFull);
    const Response r = post(R"({"type":"nop"})");
    EXPECT_EQ(r.status, 503);
    EXPECT_EQ(code_of(r), "queue_full");
    EXPECT_EQ(header_of(r, "Retry-After"), "1");
    EXPECT_TRUE(bridge_.sent_commands().empty());
}

TEST_F(ApiCommands, ACommandTheBridgeRefusesIsABadRequest) {
    bridge_.set_command_outcome(CommandOutcome::kInvalid);
    const Response r = post(R"({"type":"nop"})");
    EXPECT_EQ(r.status, 400);
    EXPECT_EQ(code_of(r), "invalid_command");
}

TEST_F(ApiCommands, ABridgeThatLostTheRegionBetweenTheReadAndTheSendIsUnavailable) {
    bridge_.set_command_outcome(CommandOutcome::kRtUnavailable);
    const Response r = post(R"({"type":"nop"})");
    EXPECT_EQ(r.status, 503);
    EXPECT_EQ(code_of(r), "rt_unavailable");
}

TEST_F(ApiCommands, EveryCommandIsRecordedWithWhoAskedAndWhatCameOfIt) {
    post(R"({"type":"set_mode","argument":2})");
    bridge_.set_command_outcome(CommandOutcome::kQueueFull);
    post(R"({"type":"reset_counters"})");
    bridge_.set_command_outcome(CommandOutcome::kQueued);
    bridge_.set(live(5000 * 1000000ULL));
    post(R"({"type":"nop"})");
    post(R"({"type":"set_mode","argument":9})");

    const std::vector<CommandAudit> got = sink_.commands();
    ASSERT_EQ(got.size(), 4U);
    EXPECT_EQ(got[0].user, "ana");
    EXPECT_EQ(got[0].remote_address, "10.0.0.7");
    EXPECT_EQ(got[0].type, "set_mode");
    EXPECT_EQ(got[0].argument, 2);
    EXPECT_EQ(got[0].id, 1U);
    EXPECT_EQ(got[0].result, "queued");
    EXPECT_EQ(got[1].type, "reset_counters");
    EXPECT_EQ(got[1].result, "queue_full");
    EXPECT_EQ(got[2].result, "rt_unavailable");
    EXPECT_EQ(got[2].id, 0U);
    EXPECT_EQ(got[3].result, "invalid");
    EXPECT_EQ(got[3].argument, 9);
}

TEST_F(ApiCommands, WhatIsNotACommandAtAllLeavesNoCommandRecord) {
    // The request is in the record of the requests; there is no command to describe.
    post("not json");
    post(R"({"type":"reboot"})");
    EXPECT_TRUE(sink_.commands().empty());
}

TEST(ApiCommandsWithoutASink, ACommandStillGoesThrough) {
    FakeBridge bridge;
    BridgeSnapshot s;
    s.connected           = true;
    s.has_status          = true;
    s.read_at_ns          = 100 * kSecond;
    s.status.timestamp_ns = s.read_at_ns;
    bridge.set(s);
    Router router;
    ASSERT_TRUE(register_command_routes(&router, &bridge, &bridge, CommandRoutesConfig(), nullptr));
    Request r;
    r.method = Method::kPost;
    r.path   = "/api/v1/commands";
    r.body   = R"({"type":"nop"})";
    EXPECT_EQ(router.dispatch(r).status, 202);
}

TEST_F(ApiCommands, OnlyPostIsARoute) {
    Request r;
    r.path = "/api/v1/commands";
    for (const Method m : {Method::kGet, Method::kPut, Method::kDelete}) {
        r.method              = m;
        const Response answer = router_.dispatch(r);
        EXPECT_TRUE(answer.status == 405 || answer.status == 404) << answer.status;
    }
    EXPECT_TRUE(bridge_.sent_commands().empty());
}
