// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The harness of the server spike (E5.2): that the minimal application answers as the numbers
// assume it does, because a measurement of a server that answers with errors says nothing, and
// that the executables of the spike start and are the ones that serve. The measuring itself is
// scripts/bench-server.sh, run by hand.

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <csignal>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "bench_app.h"
#include "child_process.h"
#include "tcp_client.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

using nlohmann::json;
using webhmi::testing_support::ChildProcess;
using webhmi::testing_support::command_for;
using webhmi::testing_support::http_exchange;
namespace http = webhmi::http;

namespace {

http::Request get(const std::string& path) {
    http::Request request;
    request.method = http::Method::kGet;
    request.path   = path;
    return request;
}

}  // namespace

TEST(ServerBenchApp, PingIsTheSmallestAnswer) {
    const http::Dispatcher dispatch = webhmi::server_bench::make_dispatcher();
    const http::Response response   = dispatch(get("/ping"));
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(response.body, "pong");
}

TEST(ServerBenchApp, StatusIsJsonOfAboutTheSizeOfTheRealOne) {
    const http::Dispatcher dispatch = webhmi::server_bench::make_dispatcher();
    const http::Response response   = dispatch(get("/status"));
    EXPECT_EQ(response.status, 200);
    EXPECT_TRUE(json::accept(response.body)) << response.body;
    EXPECT_GE(response.body.size(), 350U);
    EXPECT_LE(response.body.size(), 500U);
    EXPECT_EQ(response.header("Content-Type").value_or(""), "application/json");
}

TEST(ServerBenchApp, EchoCountsTheBodyAndSaysNothingElseAboutIt) {
    const http::Dispatcher dispatch = webhmi::server_bench::make_dispatcher();
    http::Request request;
    request.method                = http::Method::kPost;
    request.path                  = "/echo";
    request.body                  = std::string(1234, 'x');
    const http::Response response = dispatch(request);
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(response.body, R"({"bytes":1234})");
}

TEST(ServerBenchApp, WhatItDoesNotKnowIsNotFound) {
    const http::Dispatcher dispatch = webhmi::server_bench::make_dispatcher();
    EXPECT_EQ(dispatch(get("/nothing")).status, 404);
}

// The executables, as scripts/bench-server.sh starts them.
TEST(ServerBenchProcess, TheHttplibExecutableListensAndAnswersTheThreeRoutes) {
    ChildProcess server;
    ASSERT_TRUE(server.start(command_for(WEBHMI_EMULATOR, WEBHMI_BENCH_HTTPLIB_PATH,
                                         {"--port", "0", "--threads", "2"})));
    std::string line;
    ASSERT_TRUE(server.wait_for_stdout("listening on", 30000, &line)) << server.stderr_text();
    EXPECT_NE(line.find("webhmi-bench httplib"), std::string::npos) << line;
    const auto port = static_cast<std::uint16_t>(std::stoi(line.substr(line.rfind(':') + 1)));
    ASSERT_NE(port, 0);

    EXPECT_EQ(http_exchange(port, "GET", "/ping").body, "pong");
    EXPECT_EQ(http_exchange(port, "GET", "/status").status, 200);
    EXPECT_EQ(http_exchange(port, "POST", "/echo", "", "abc").body, R"({"bytes":3})");

    ASSERT_TRUE(server.send_signal(SIGTERM));
    int code = -99;
    ASSERT_TRUE(server.wait_exit(15000, &code));
    EXPECT_EQ(code, 0);
}

TEST(ServerBenchProcess, TheBaselineHasNoServerAndSaysSo) {
    ChildProcess baseline;
    ASSERT_TRUE(baseline.start(command_for(WEBHMI_EMULATOR, WEBHMI_BENCH_BASELINE_PATH, {})));
    std::string line;
    ASSERT_TRUE(baseline.wait_for_stdout("listening on", 30000, &line)) << baseline.stderr_text();
    EXPECT_NE(line.find("webhmi-bench baseline: listening on 127.0.0.1:0"), std::string::npos)
        << "port 0 is how scripts/bench-server.sh knows there is nothing to load: " << line;
    ASSERT_TRUE(baseline.send_signal(SIGTERM));
    int code = -99;
    ASSERT_TRUE(baseline.wait_exit(15000, &code));
    EXPECT_EQ(code, 0);
}

TEST(ServerBenchProcess, ABadOptionIsRefusedBeforeAnythingStarts) {
    ChildProcess server;
    ASSERT_TRUE(server.start(
        command_for(WEBHMI_EMULATOR, WEBHMI_BENCH_HTTPLIB_PATH, {"--threads", "many"})));
    int code = -99;
    ASSERT_TRUE(server.wait_exit(15000, &code));
    EXPECT_EQ(code, 2);
    EXPECT_NE(server.stderr_text().find("bad value"), std::string::npos);
}

// The probes that measure what a WebSocket connection costs: that they listen, push to the clients
// that webhmi-ws-load opens, and stop. (What they cost is bench-ws.sh, by hand.)
namespace {

void a_probe_pushes_to_its_clients(const char* path, const std::string& name) {
    ChildProcess probe;
    ASSERT_TRUE(probe.start(command_for(WEBHMI_EMULATOR, path, {"--port", "0"}))) << name;
    std::string line;
    ASSERT_TRUE(probe.wait_for_stdout("listening on", 30000, &line)) << name << probe.stderr_text();
    EXPECT_NE(line.find("webhmi-bench " + name), std::string::npos) << line;
    const std::string port = line.substr(line.rfind(':') + 1);

    EXPECT_EQ(http_exchange(static_cast<std::uint16_t>(std::stoi(port)), "GET", "/ping").body,
              "pong")
        << name;

    ChildProcess load;
    ASSERT_TRUE(load.start(command_for(
        WEBHMI_EMULATOR, WEBHMI_WS_LOAD_PATH,
        {"--url", "ws://127.0.0.1:" + port + "/ws", "--clients", "3", "--seconds", "3"})));
    int load_code = -99;
    ASSERT_TRUE(load.wait_exit(30000, &load_code)) << name;
    const std::string out = load.stdout_text();
    EXPECT_EQ(load_code, 0) << name << ": " << out << load.stderr_text();
    EXPECT_NE(out.find("\"connected\":3"), std::string::npos) << name << ": " << out;
    // Three clients, ten messages a second each, for about three seconds.
    const std::size_t at = out.find("\"messages\":");
    ASSERT_NE(at, std::string::npos) << out;
    EXPECT_GT(std::stoull(out.substr(at + 11)), 30U) << name << ": " << out;

    ASSERT_TRUE(probe.send_signal(SIGTERM));
    int code = -99;
    ASSERT_TRUE(probe.wait_exit(15000, &code)) << name;
    EXPECT_EQ(code, 0) << name;
}

}  // namespace

TEST(ServerBenchProbes, TheHttplibProbePushesToItsClientsAndStops) {
    a_probe_pushes_to_its_clients(WEBHMI_BENCH_WS_HTTPLIB_PATH, "ws-httplib");
}

#ifdef WEBHMI_TEST_MONGOOSE
TEST(ServerBenchProbes, TheMongooseProbePushesToItsClientsAndStops) {
    a_probe_pushes_to_its_clients(WEBHMI_BENCH_WS_MONGOOSE_PATH, "ws-mongoose");
}
#endif

TEST(ServerBenchProbes, ABadOptionIsRefusedBeforeAnythingStarts) {
    ChildProcess probe;
    ASSERT_TRUE(probe.start(
        command_for(WEBHMI_EMULATOR, WEBHMI_BENCH_WS_HTTPLIB_PATH, {"--threads", "many"})));
    int code = -99;
    ASSERT_TRUE(probe.wait_exit(15000, &code));
    EXPECT_EQ(code, 2);
}
