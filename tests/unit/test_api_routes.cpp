// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/api/routes.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "http_test_util.h"
#include "webhmi/api/bridge_reader.h"
#include "webhmi/api/fake_bridge.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/core/version.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

using namespace webhmi::api;  // NOLINT(google-build-using-namespace)
using nlohmann::json;
using webhmi::http::Method;
using webhmi::http::Request;
using webhmi::http::Response;
using webhmi::http::Router;
using webhmi::testing_support::header_of;

namespace {

constexpr std::uint64_t kSecond = 1000000000ULL;

class ApiRoutes : public ::testing::Test {
protected:
    void SetUp() override { ASSERT_TRUE(register_routes(&router_, &bridge_, config_)); }

    Response get(const std::string& path) const {
        Request r;
        r.method = Method::kGet;
        r.path   = path;
        return router_.dispatch(r);
    }

    json status_json() const { return json::parse(get("/api/v1/status").body); }

    // A snapshot with an RT side that is up and published a status `age_ns` ago.
    static BridgeSnapshot live(std::uint64_t age_ns) {
        BridgeSnapshot s;
        s.connected                = true;
        s.has_status               = true;
        s.read_at_ns               = 100 * kSecond;
        s.status.timestamp_ns      = s.read_at_ns - age_ns;
        s.status.cycle_count       = 123456;
        s.status.mode              = 2;
        s.status.flags             = 5;
        s.status.worst_lateness_ns = 987654;
        s.status.commands_applied  = 11;
        s.status.commands_rejected = 3;
        s.telemetry.queued         = 7;
        s.telemetry.dropped        = 2;
        s.telemetry.high_water     = 40;
        s.telemetry.capacity       = 1024;
        return s;
    }

    ApiConfig config_;  // stale after 1000 ms
    FakeBridge bridge_;
    Router router_;
};

}  // namespace

TEST_F(ApiRoutes, HealthSaysTheProcessIsUp) {
    const Response r = get("/api/v1/health");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, R"({"status":"ok"})");
    EXPECT_EQ(header_of(r, "Content-Type"), "application/json");
    EXPECT_EQ(header_of(r, "Cache-Control"), "no-store");
}

TEST_F(ApiRoutes, HealthAnswersWithoutTouchingTheBridge) {
    // A liveness probe that depended on the RT side would report this process
    // as down whenever the RT side is.
    get("/api/v1/health");
    EXPECT_EQ(bridge_.reads(), 0);
}

TEST_F(ApiRoutes, VersionSaysWhatIsRunning) {
    const json body = json::parse(get("/api/v1/version").body);
    EXPECT_EQ(body["version"], webhmi::version());
    EXPECT_EQ(body["api"], "v1");
    EXPECT_EQ(body["bridge"]["major"], webhmi::bridge::kVersionMajor);
    EXPECT_EQ(body["bridge"]["minor"], webhmi::bridge::kVersionMinor);
}

TEST_F(ApiRoutes, TheEndpointsAreReadOnly) {
    for (const char* path : {"/api/v1/health", "/api/v1/version", "/api/v1/status"}) {
        Request r;
        r.path = path;
        for (const Method m : {Method::kPost, Method::kPut, Method::kDelete, Method::kPatch}) {
            r.method           = m;
            const Response out = router_.dispatch(r);
            EXPECT_EQ(out.status, 405) << path;
            EXPECT_EQ(header_of(out, "Allow"), "GET, HEAD") << path;
        }
    }
}

TEST_F(ApiRoutes, HeadWorksAndHasNoBody) {
    Request r;
    r.method           = Method::kHead;
    r.path             = "/api/v1/health";
    const Response out = router_.dispatch(r);
    EXPECT_EQ(out.status, 200);
    EXPECT_TRUE(out.body.empty());
    EXPECT_EQ(header_of(out, "Content-Length"), "15");
}

TEST_F(ApiRoutes, UnknownPathsAreOurJsonNotFound) {
    for (const char* path : {"/", "/api", "/api/v1", "/api/v2/status", "/api/v1/status/",
                             "/api/v1/statuses", "/API/v1/status"}) {
        const Response r = get(path);
        EXPECT_EQ(r.status, 404) << path;
        EXPECT_NE(r.body.find("not_found"), std::string::npos) << path;
    }
}

TEST_F(ApiRoutes, StatusWhenTheRtSideHasNeverBeenSeen) {
    bridge_.set(BridgeSnapshot());  // not connected
    const Response r = get("/api/v1/status");
    EXPECT_EQ(r.status, 200) << "the RT side being absent is not an error of the request";
    EXPECT_EQ(r.body,
              R"({"rt":{"age_ms":null,"state":"disconnected"},"status":null,"telemetry":null})");
}

TEST_F(ApiRoutes, StatusWhenTheRegionIsThereButNothingIsPublishedYet) {
    BridgeSnapshot s;
    s.connected          = true;
    s.telemetry.capacity = 1024;
    bridge_.set(s);
    const json body = status_json();
    EXPECT_EQ(body["rt"]["state"], "waiting");
    EXPECT_TRUE(body["rt"]["age_ms"].is_null());
    EXPECT_TRUE(body["status"].is_null());
    EXPECT_EQ(body["telemetry"]["capacity"], 1024);
}

TEST_F(ApiRoutes, StatusWhenTheRtSideIsCurrent) {
    bridge_.set(live(1500000));  // 1.5 ms old
    const json body = status_json();

    EXPECT_EQ(body["rt"]["state"], "ok");
    EXPECT_DOUBLE_EQ(body["rt"]["age_ms"].get<double>(), 1.5);

    EXPECT_EQ(body["status"]["cycle_count"], 123456);
    EXPECT_EQ(body["status"]["mode"], 2);
    EXPECT_EQ(body["status"]["flags"], 5);
    EXPECT_EQ(body["status"]["worst_lateness_ns"], 987654);
    EXPECT_EQ(body["status"]["commands_applied"], 11);
    EXPECT_EQ(body["status"]["commands_rejected"], 3);

    EXPECT_EQ(body["telemetry"]["queued"], 7);
    EXPECT_EQ(body["telemetry"]["dropped"], 2);
    EXPECT_EQ(body["telemetry"]["high_water"], 40);
    EXPECT_EQ(body["telemetry"]["capacity"], 1024);
}

TEST_F(ApiRoutes, AStatusOlderThanTheLimitIsFlaggedStaleButStillShown) {
    bridge_.set(live(1000 * 1000000ULL + 1));  // one nanosecond past 1000 ms
    const json body = status_json();
    EXPECT_EQ(body["rt"]["state"], "stale");
    EXPECT_GT(body["rt"]["age_ms"].get<double>(), 1000.0);
    EXPECT_EQ(body["status"]["cycle_count"], 123456) << "the last known values stay visible";
}

TEST_F(ApiRoutes, TheStaleLimitIsInclusive) {
    bridge_.set(live(1000 * 1000000ULL));  // exactly 1000 ms
    EXPECT_EQ(status_json()["rt"]["state"], "ok");
    bridge_.set(live(999 * 1000000ULL));
    EXPECT_EQ(status_json()["rt"]["state"], "ok");
}

TEST_F(ApiRoutes, TheStaleLimitComesFromTheConfiguration) {
    Router other;
    ApiConfig strict;
    strict.stale_after_ms = 10;
    ASSERT_TRUE(register_routes(&other, &bridge_, strict));
    bridge_.set(live(50 * 1000000ULL));  // 50 ms old

    Request r;
    r.path = "/api/v1/status";
    EXPECT_EQ(json::parse(other.dispatch(r).body)["rt"]["state"], "stale");
    EXPECT_EQ(json::parse(router_.dispatch(r).body)["rt"]["state"], "ok");
}

TEST_F(ApiRoutes, AStampAheadOfTheReadingIsAgeZeroNotAHugeNumber) {
    BridgeSnapshot s      = live(0);
    s.status.timestamp_ns = s.read_at_ns + 5 * kSecond;  // the future
    bridge_.set(s);
    const json body = status_json();
    EXPECT_EQ(body["rt"]["state"], "ok");
    EXPECT_DOUBLE_EQ(body["rt"]["age_ms"].get<double>(), 0.0);
}

TEST_F(ApiRoutes, CountersTooBigForADoubleSurviveExactly) {
    BridgeSnapshot s     = live(0);
    s.status.cycle_count = (1ULL << 60) + 1;
    bridge_.set(s);
    EXPECT_NE(get("/api/v1/status").body.find("1152921504606846977"), std::string::npos)
        << "serialised as an integer, not rounded through a floating-point number";
}

TEST_F(ApiRoutes, TheSameStateGivesTheSameBytes) {
    bridge_.set(live(2000000));
    const std::string first = get("/api/v1/status").body;
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(get("/api/v1/status").body, first);
    }
    // Keys are in a fixed (sorted) order, so output can be compared byte for byte.
    EXPECT_LT(first.find("\"rt\""), first.find("\"status\""));
    EXPECT_LT(first.find("\"status\""), first.find("\"telemetry\""));
}

TEST_F(ApiRoutes, EachStatusRequestReadsTheBridgeOnce) {
    bridge_.set(live(0));
    get("/api/v1/status");
    get("/api/v1/status");
    EXPECT_EQ(bridge_.reads(), 2);
}

TEST_F(ApiRoutes, RegisteringTwiceIsRefused) {
    EXPECT_FALSE(register_routes(&router_, &bridge_, config_)) << "the routes already exist";
}

namespace {

class ThrowingBridge final : public IBridgeReader {
public:
    BridgeSnapshot read() override {
        throw std::runtime_error("shared memory exploded: /dev/shm/x");
    }
    std::size_t drain_telemetry(webhmi::bridge::TelemetryEvent* /*out*/,
                                std::size_t /*max*/) override {
        return 0;
    }
};

}  // namespace

TEST(ApiRoutesFailure, AReaderThatThrowsIsAn500ThatDoesNotLeak) {
    ThrowingBridge bridge;
    Router router;
    ASSERT_TRUE(register_routes(&router, &bridge, ApiConfig()));
    Request r;
    r.path             = "/api/v1/status";
    const Response out = router.dispatch(r);
    EXPECT_EQ(out.status, 500);
    EXPECT_EQ(out.body.find("/dev/shm"), std::string::npos);
    EXPECT_EQ(router
                  .dispatch([] {
                      Request h;
                      h.path = "/api/v1/health";
                      return h;
                  }())
                  .status,
              200)
        << "and the other endpoints are unaffected";
}
