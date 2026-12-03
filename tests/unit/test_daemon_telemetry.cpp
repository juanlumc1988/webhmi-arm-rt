// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// E4: the telemetry as the daemon serves it, in this process, against a real shared-memory region
// and the RT simulator that fills it, over real sockets: what a browser would get. The pieces are
// tested on their own (the layer, the pump, the hub, the protocol); this is that they are joined as
// they are meant to be: the same limits and authentication as every request, the rate that was
// asked for, a restart of either side, and the thread the memory floor counts.

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <gtest/gtest.h>

#include "rt_sim/rt_sim.h"
#include "tcp_client.h"
#include "webhmi/bridge/shm_region.h"
#include "webhmi/config/config.h"
#include "webhmi/daemon/daemon.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"
#include "webhmi/security/role.h"
#include "ws_client.h"
#include "ws_schema.h"

namespace {

using namespace std::chrono_literals;

using nlohmann::json;
using webhmi::daemon::Daemon;
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::telemetry_problems;
using webhmi::testing_support::WsRawClient;
namespace config   = webhmi::config;
namespace http     = webhmi::http;
namespace ws_close = webhmi::http::ws_close;

constexpr const char* kPath = "/api/v1/telemetry";

std::string unique_region() {
    static std::atomic<int> counter{0};
    return "/webhmi-tele-" + std::to_string(::getpid()) + "-" + std::to_string(counter++);
}

// The shared profile, a free port, a region of its own, and a rate that makes the tests short.
config::Config local_config() {
    config::Config c           = config::load_profile("shared").config;
    c.server.port              = 0;
    c.bridge.region            = unique_region();
    c.telemetry.rate_hz        = 50;
    c.telemetry.max_websockets = 4;
    return c;
}

template <typename Condition> bool wait_for(Condition condition, std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

// The RT side: a region of the bridge, and the simulator filling it (a status each cycle, and a
// telemetry event each cycle, on four signals) from a thread of its own.
class RtSide {
public:
    explicit RtSide(const std::string& region_name, std::uint32_t signals = 4) {
        EXPECT_TRUE(webhmi::bridge::SharedRegion::create(region_name.c_str(),
                                                         webhmi::bridge::CreateOptions(), &region_)
                        .ok());
        webhmi::rt_sim::Config sim;
        sim.period_us = 1000;
        sim.signals   = signals;
        simulator_    = std::make_unique<webhmi::rt_sim::RtSimulator>(&region_, sim);
        thread_       = std::thread([this] { simulator_->run(stop_, 0); });
    }
    ~RtSide() {
        stop_.store(true);
        thread_.join();
    }
    RtSide(const RtSide&)            = delete;
    RtSide& operator=(const RtSide&) = delete;

private:
    webhmi::bridge::SharedRegion region_;
    std::unique_ptr<webhmi::rt_sim::RtSimulator> simulator_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// Frames for `window` from a connected client; each as the JSON it is.
std::vector<json> read_frames(WsRawClient* client, std::chrono::milliseconds window) {
    std::vector<json> frames;
    const auto deadline = std::chrono::steady_clock::now() + window;
    while (std::chrono::steady_clock::now() < deadline) {
        std::string text;
        if (client->read_text(&text, 100)) {
            frames.push_back(json::parse(text));
        } else if (client->got_close() || client->eof()) {
            break;
        }
    }
    return frames;
}

}  // namespace

TEST(DaemonTelemetry,
     FramesOfTheRtSideReachAClientAtTheRateThatWasAskedForAndAsTheDocumentSaysTheyAre) {
    const config::Config options = local_config();
    const RtSide rt(options.bridge.region);
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    WsRawClient client;
    int status = 0;
    ASSERT_TRUE(client.open(daemon.port(), kPath, &status)) << status;
    const std::vector<json> frames = read_frames(&client, 1000ms);

    // 50 Hz for a second: not one more than the rate allows (and two of slack for the edges), and a
    // good part of them, whatever the machine is doing.
    EXPECT_LE(frames.size(), 53U);
    EXPECT_GE(frames.size(), 15U);
    std::uint64_t last_seq = 0;
    for (const json& frame : frames) {
        EXPECT_TRUE(telemetry_problems("TelemetryFrame", frame.dump()).empty()) << frame.dump();
        EXPECT_GT(frame.at("seq").get<std::uint64_t>(), last_seq) << "in order, none twice";
        last_seq = frame.at("seq").get<std::uint64_t>();
        EXPECT_EQ(frame.at("signals").size(), 4U) << "the four signals of the simulator";
        EXPECT_EQ(frame.at("rt_dropped"), 0);
    }
    // The ring is being consumed: with a pump that took nothing, 1000 events a second would fill
    // a ring of 1024 in a second and the simulator's would be dropped.
    EXPECT_GT(daemon.telemetry_counters().events, 500U);
    EXPECT_GT(daemon.telemetry_counters().coalesced, 400U)
        << "about 20 events to a frame, 4 signals";

    // And the books balance: every frame built went to the one client, as queued or as replacing.
    // Counted once the pump has stopped: while it runs, a frame can be in the hub's count and not
    // yet in its own.
    daemon.stop();
    const auto hub = daemon.telemetry_hub()->counters();
    EXPECT_EQ(hub.frames_queued + hub.frames_replaced, daemon.telemetry_counters().frames);
}

TEST(DaemonTelemetry, AClientThatConnectsBeforeTheRtSideExistsGetsFramesWhenItAppears) {
    const config::Config options = local_config();
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    WsRawClient client;
    ASSERT_TRUE(client.open(daemon.port(), kPath));
    EXPECT_TRUE(read_frames(&client, 300ms).empty()) << "nothing to say, and nothing said";
    EXPECT_TRUE(client.read_text(&error, 1) == false);

    const RtSide rt(options.bridge.region);
    // The pump looks for the region again on its own (the reader retries every 500 ms).
    std::string frame;
    EXPECT_TRUE(client.read_text(&frame, 4000))
        << "the same connection, and now there is something";
    EXPECT_TRUE(telemetry_problems("TelemetryFrame", frame).empty()) << frame;
}

TEST(DaemonTelemetry, WithNobodyConnectedTheRingIsStillTakenOffSoThatItNeverFills) {
    const config::Config options = local_config();
    const RtSide rt(options.bridge.region);
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    ASSERT_TRUE(wait_for([&] { return daemon.telemetry_counters().discarded > 1000; }, 5000ms))
        << "events taken off with nobody to send them to";
    EXPECT_EQ(daemon.telemetry_counters().frames, 0U) << "and no frame built for them";
    const json status = json::parse(http_exchange(daemon.port(), "GET", "/api/v1/status").body);
    ASSERT_TRUE(status.contains("telemetry") && status["telemetry"].is_object()) << status.dump();
    EXPECT_EQ(status["telemetry"]["dropped"], 0) << "the RT side lost none for want of a reader";
}

TEST(DaemonTelemetry, APlainGetOfTheEndpointSaysWhatItIs) {
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(local_config(), &error)) << error;
    const auto answer = http_exchange(daemon.port(), "GET", kPath);
    EXPECT_EQ(answer.status, 426);
    EXPECT_EQ(answer.header("Upgrade"), "websocket");
    EXPECT_EQ(json::parse(answer.body)["error"]["code"], "upgrade_required");
    EXPECT_EQ(http_exchange(daemon.port(), "POST", kPath).status, 405)
        << "and the path has a method";
}

TEST(DaemonTelemetry, TheUpgradeIsRefusedAsAnyRequestIsByTheAuthentication) {
    // Allows only a request that says who it is.
    class NeedsAToken final : public http::IAuthenticator {
    public:
        http::AuthResult check(const http::Request& request) override {
            const auto token = request.header("Authorization");
            if (!token) {
                return http::AuthResult::unauthorized("Bearer");
            }
            return *token == "Bearer s3cret" ? http::AuthResult::allow()
                                             : http::AuthResult::forbidden();
        }
    };
    Daemon::Dependencies dependencies;
    dependencies.auth_factory = [](const std::string&, webhmi::security::Role,
                                   std::string*) -> std::unique_ptr<http::IAuthenticator> {
        return std::make_unique<NeedsAToken>();
    };
    Daemon daemon(std::move(dependencies));
    std::string error;
    config::Config options = local_config();
    options.auth.mode      = "token";
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    WsRawClient anonymous;
    int status = 0;
    EXPECT_FALSE(anonymous.open(daemon.port(), kPath, &status));
    EXPECT_EQ(status, 401);
    WsRawClient wrong;
    EXPECT_FALSE(
        wrong.open(daemon.port(), kPath, &status, nullptr, "Authorization: Bearer nope\r\n"));
    EXPECT_EQ(status, 403);
    WsRawClient known;
    EXPECT_TRUE(
        known.open(daemon.port(), kPath, &status, nullptr, "Authorization: Bearer s3cret\r\n"));
    EXPECT_EQ(status, 101);
    // The handler is told on the connection's own thread, a moment after the client has its 101.
    EXPECT_TRUE(wait_for([&] { return daemon.telemetry_hub()->counters().opened == 1; }, 3000ms));
    EXPECT_EQ(daemon.telemetry_hub()->counters().opened, 1U) << "only the one that was let through";
}

TEST(DaemonTelemetry, NoMoreClientsThanAreAllowedAndAPlainRequestIsStillServedWithEveryOneOpen) {
    config::Config options           = local_config();
    options.telemetry.max_websockets = 2;
    options.server.threads = 1;  // one thread for requests, and the clients' threads beyond it
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    WsRawClient a;
    WsRawClient b;
    WsRawClient c;
    int status = 0;
    ASSERT_TRUE(a.open(daemon.port(), kPath));
    ASSERT_TRUE(b.open(daemon.port(), kPath));
    ASSERT_TRUE(
        wait_for([&] { return daemon.telemetry_hub()->counters().connections == 2; }, 3000ms));
    std::string head;
    EXPECT_FALSE(c.open(daemon.port(), kPath, &status, &head));
    EXPECT_EQ(status, 503);
    EXPECT_NE(head.find("Retry-After"), std::string::npos) << head;

    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").body, R"({"status":"ok"})")
        << "the clients did not take the thread that serves requests";
}

TEST(DaemonTelemetry, WithNoRateOrNoRoomThereIsNoEndpointNoPumpAndNoThread) {
    for (const bool no_rate : {true, false}) {
        config::Config options                                                   = local_config();
        (no_rate ? options.telemetry.rate_hz : options.telemetry.max_websockets) = 0;
        Daemon daemon;
        std::string error;
        ASSERT_TRUE(daemon.start(options, &error)) << error;
        EXPECT_EQ(daemon.telemetry_hub(), nullptr);
        EXPECT_EQ(http_exchange(daemon.port(), "GET", kPath).status, 404) << "not here";
        WsRawClient client;
        int status = 0;
        EXPECT_FALSE(client.open(daemon.port(), kPath, &status));
        EXPECT_EQ(status, 404);
        EXPECT_EQ(daemon.telemetry_counters().ticks, 0U);
    }
}

TEST(DaemonTelemetry, StoppingTheDaemonEndsTheClientsWith1001) {
    const config::Config options = local_config();
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    WsRawClient client;
    ASSERT_TRUE(client.open(daemon.port(), kPath));
    ASSERT_TRUE(
        wait_for([&] { return daemon.telemetry_hub()->counters().connections == 1; }, 3000ms));
    std::thread stopper([&] { daemon.stop(); });
    EXPECT_TRUE(client.wait_for_close(5000));
    stopper.join();
    EXPECT_EQ(client.close_code(), ws_close::kGoingAway);
    EXPECT_FALSE(daemon.running());
}

TEST(DaemonTelemetry, ADaemonStartedAgainServesTheTelemetryAgainAndWithoutItWhenItIsNoLongerAsked) {
    config::Config options = local_config();
    Daemon daemon;
    std::string error;
    for (int round = 0; round < 2; ++round) {
        ASSERT_TRUE(daemon.start(options, &error)) << round << ": " << error;
        WsRawClient client;
        EXPECT_TRUE(client.open(daemon.port(), kPath)) << round;
        std::thread stopper([&] { daemon.stop(); });
        client.wait_for_close(5000);
        stopper.join();
    }
    options.telemetry.rate_hz = 0;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    WsRawClient client;
    int status = 0;
    EXPECT_FALSE(client.open(daemon.port(), kPath, &status));
    EXPECT_EQ(status, 404) << "the endpoint of the first start is gone";
    EXPECT_EQ(daemon.telemetry_hub(), nullptr);
}

TEST(DaemonTelemetry, APingGetsAPongThatConformsToTheDocument) {
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(local_config(), &error)) << error;
    WsRawClient client;
    ASSERT_TRUE(client.open(daemon.port(), kPath));
    ASSERT_TRUE(client.send_text(R"({"v":1,"type":"ping","id":"t1"})"));
    std::string pong;
    ASSERT_TRUE(client.read_text(&pong, 3000));
    EXPECT_EQ(pong, R"({"v":1,"type":"pong","id":"t1"})");
    EXPECT_TRUE(telemetry_problems("Pong", pong).empty());
    ASSERT_TRUE(client.send_text(R"({"v":9,"type":"ping"})"));
    std::string refusal;
    ASSERT_TRUE(client.read_text(&refusal, 3000));
    EXPECT_TRUE(telemetry_problems("Error", refusal).empty()) << refusal;
    EXPECT_TRUE(client.wait_for_close(5000));
    EXPECT_EQ(client.close_code(), ws_close::kPolicyViolation);
}
