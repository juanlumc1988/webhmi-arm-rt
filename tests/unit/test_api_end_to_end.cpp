// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The pieces together, over a real socket: the RT-side simulator feeding a
// shared-memory region, the reader of the web side, the API, and the server.

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "rt_sim/rt_sim.h"
#include "tcp_client.h"
#include "webhmi/api/routes.h"
#include "webhmi/api/shm_bridge_reader.h"
#include "webhmi/bridge/shm_region.h"
#include "webhmi/http/httplib_server.h"
#include "webhmi/http/router.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

using nlohmann::json;
using webhmi::testing_support::http_exchange;

namespace {

std::string unique_name() {
    static std::atomic<int> counter{0};
    return "/webhmi-e2e-" + std::to_string(::getpid()) + "-" + std::to_string(counter++);
}

}  // namespace

TEST(ApiEndToEnd, AnHttpClientSeesWhatTheRtSimulatorIsDoing) {
    const std::string name = unique_name();

    webhmi::api::ShmBridgeReader::Options options;
    options.region_name = name;
    webhmi::api::ShmBridgeReader reader(options);

    webhmi::http::Router router;
    ASSERT_TRUE(webhmi::api::register_routes(&router, &reader, webhmi::api::ApiConfig()));

    webhmi::http::HttplibServer server;
    webhmi::http::ServerConfig config;
    config.port = 0;
    ASSERT_TRUE(server.start(
        config, [&router](const webhmi::http::Request& r) { return router.dispatch(r); }, nullptr));

    // Before the RT side exists: a clear answer, not an error.
    const auto before = http_exchange(server.port(), "GET", "/api/v1/status");
    ASSERT_EQ(before.status, 200) << before.raw;
    EXPECT_EQ(json::parse(before.body)["rt"]["state"], "disconnected");

    // The RT side comes up and runs.
    webhmi::bridge::SharedRegion region;
    ASSERT_TRUE(
        webhmi::bridge::SharedRegion::create(name.c_str(), webhmi::bridge::CreateOptions(), &region)
            .ok());
    webhmi::rt_sim::Config sim_config;
    sim_config.period_us = 1000;
    webhmi::rt_sim::RtSimulator sim(&region, sim_config);
    std::atomic<bool> stop{false};
    std::thread rt([&] { sim.run(stop, 0); });

    // The reader notices on its own, within its retry interval, and the status
    // then advances from one request to the next.
    json first;
    for (int i = 0; i < 100 && first["rt"]["state"] != "ok"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        first = json::parse(http_exchange(server.port(), "GET", "/api/v1/status").body);
    }
    ASSERT_EQ(first["rt"]["state"], "ok") << first.dump();
    EXPECT_TRUE(first["status"]["cycle_count"].is_number_unsigned());
    EXPECT_EQ(first["telemetry"]["capacity"], 1024);

    // Until it has moved, not for a time that is enough on one machine and not on a loaded one.
    json later;
    for (int i = 0; i < 500; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        later = json::parse(http_exchange(server.port(), "GET", "/api/v1/status").body);
        if (later["status"]["cycle_count"].get<std::uint64_t>() >
            first["status"]["cycle_count"].get<std::uint64_t>()) {
            break;
        }
    }
    EXPECT_GT(later["status"]["cycle_count"].get<std::uint64_t>(),
              first["status"]["cycle_count"].get<std::uint64_t>())
        << "the RT side is running, and the API shows it moving";

    stop.store(true);
    rt.join();
    server.stop();
}

TEST(ApiEndToEnd, HealthAndVersionAreServedWithNoRtSideAtAll) {
    webhmi::api::ShmBridgeReader::Options options;
    options.region_name = unique_name();
    webhmi::api::ShmBridgeReader reader(options);
    webhmi::http::Router router;
    ASSERT_TRUE(webhmi::api::register_routes(&router, &reader, webhmi::api::ApiConfig()));
    webhmi::http::HttplibServer server;
    webhmi::http::ServerConfig config;
    config.port = 0;
    ASSERT_TRUE(server.start(
        config, [&router](const webhmi::http::Request& r) { return router.dispatch(r); }, nullptr));

    EXPECT_EQ(http_exchange(server.port(), "GET", "/api/v1/health").body, R"({"status":"ok"})");
    EXPECT_EQ(json::parse(http_exchange(server.port(), "GET", "/api/v1/version").body)["api"],
              "v1");
}
