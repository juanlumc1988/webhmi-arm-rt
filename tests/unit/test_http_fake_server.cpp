// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/fake_server.h"

#include <string>

#include <gtest/gtest.h>

#include "webhmi/http/router.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)

namespace {

Dispatcher echo_path() {
    return [](const Request& r) {
        Response resp;
        resp.body = r.path;
        return resp;
    };
}

}  // namespace

TEST(FakeHttpServer, ServesThroughTheDispatcherOnceStarted) {
    FakeHttpServer server;
    EXPECT_FALSE(server.running());

    std::string error;
    ASSERT_TRUE(server.start(ServerConfig(), echo_path(), &error)) << error;
    EXPECT_TRUE(server.running());

    Request req;
    req.path = "/hello";
    EXPECT_EQ(server.handle(req).body, "/hello");
}

TEST(FakeHttpServer, RefusesRequestsWhenNotRunning) {
    FakeHttpServer server;
    Request req;
    req.path = "/x";
    EXPECT_EQ(server.handle(req).status, 503) << "never started";

    server.start(ServerConfig(), echo_path(), nullptr);
    server.stop();
    EXPECT_FALSE(server.running());
    EXPECT_EQ(server.handle(req).status, 503) << "stopped";
    server.stop();  // twice is fine
}

TEST(FakeHttpServer, CannotBeStartedTwiceOrWithoutADispatcher) {
    FakeHttpServer server;
    std::string error;
    EXPECT_FALSE(server.start(ServerConfig(), Dispatcher(), &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(server.running());

    ASSERT_TRUE(server.start(ServerConfig(), echo_path(), nullptr));
    error.clear();
    EXPECT_FALSE(server.start(ServerConfig(), echo_path(), &error));
    EXPECT_EQ(error, "already running");
    EXPECT_TRUE(server.running()) << "a refused second start does not stop the first";

    EXPECT_FALSE(server.start(ServerConfig(), Dispatcher(), nullptr))
        << "a null error pointer is fine";
}

TEST(FakeHttpServer, CanBeRestartedAfterStopping) {
    FakeHttpServer server;
    ASSERT_TRUE(server.start(ServerConfig(), echo_path(), nullptr));
    server.stop();
    ASSERT_TRUE(server.start(ServerConfig(), echo_path(), nullptr));
    EXPECT_TRUE(server.running());
}

TEST(FakeHttpServer, EnforcesTheBodyLimitBeforeTheDispatcher) {
    FakeHttpServer server;
    ServerConfig config;
    config.max_body_bytes = 10;
    bool called           = false;
    ASSERT_TRUE(server.start(
        config,
        [&](const Request&) {
            called = true;
            return Response();
        },
        nullptr));

    Request req;
    req.body = std::string(10, 'x');
    EXPECT_EQ(server.handle(req).status, 200) << "exactly at the limit is allowed";
    EXPECT_TRUE(called);

    called   = false;
    req.body = std::string(11, 'x');
    EXPECT_EQ(server.handle(req).status, 413);
    EXPECT_FALSE(called) << "the dispatcher never sees an oversized body";
}

TEST(FakeHttpServer, ReportsTheConfiguredPortOrAStandIn) {
    FakeHttpServer server;
    ServerConfig config;
    config.port = 8123;
    server.start(config, echo_path(), nullptr);
    EXPECT_EQ(server.port(), 8123);
    server.stop();

    config.port = 0;
    server.start(config, echo_path(), nullptr);
    EXPECT_NE(server.port(), 0) << "a real server reports the port it got; so does the fake";
    EXPECT_EQ(server.config().host, "127.0.0.1");
}

TEST(FakeHttpServer, RunsARouterAsItsDispatcher) {
    Router router;
    router.add(Method::kGet, "/ping",
               [](const Request&) { return Response::json(200, "{\"ok\":true}"); });

    FakeHttpServer server;
    ASSERT_TRUE(server.start(
        ServerConfig(), [&router](const Request& r) { return router.dispatch(r); }, nullptr));
    Request req;
    req.path = "/ping";
    EXPECT_EQ(server.handle(req).body, "{\"ok\":true}");
    req.path = "/missing";
    EXPECT_EQ(server.handle(req).status, 404);
}

TEST(ServerConfig, DefaultsAreConservative) {
    const ServerConfig c;
    EXPECT_EQ(c.host, "127.0.0.1") << "the loopback unless asked otherwise";
    EXPECT_GT(c.read_timeout_ms, 0U);
    EXPECT_GT(c.write_timeout_ms, 0U);
    EXPECT_GT(c.idle_timeout_ms, 0U);
    EXPECT_GE(c.threads, 1U);
    EXPECT_LE(c.max_body_bytes, 1024U * 1024U);
}
