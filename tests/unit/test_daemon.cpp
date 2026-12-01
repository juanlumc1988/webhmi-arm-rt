// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The daemon as an object, in this process: what starting it needs, what refuses
// it, and what it serves. The same thing as a program, with signals and an exit
// status, is test_daemon_process.cpp.

#include "webhmi/daemon/daemon.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rt_sim/rt_sim.h"
#include "tcp_client.h"
#include "temp_tree.h"
#include "webhmi/bridge/clock.h"
#include "webhmi/bridge/shm_region.h"
#include "webhmi/daemon/options.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/types.h"

using nlohmann::json;
using namespace webhmi::daemon;  // NOLINT(google-build-using-namespace)
namespace http = webhmi::http;
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::TempTree;

namespace {

std::string unique_region() {
    static std::atomic<int> counter{0};
    return "/webhmi-daemon-" + std::to_string(::getpid()) + "-" + std::to_string(counter++);
}

DaemonOptions local_options() {
    DaemonOptions o;
    o.port   = 0;
    o.region = unique_region();
    return o;
}

}  // namespace

TEST(Daemon, StartsAndServesTheApiWithNoRtSideAtAll) {
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(local_options(), &error)) << error;
    EXPECT_TRUE(daemon.running());
    ASSERT_NE(daemon.port(), 0) << "--port 0 became a real port";

    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").body, R"({"status":"ok"})");
    const auto status = http_exchange(daemon.port(), "GET", "/api/v1/status");
    EXPECT_EQ(status.status, 200) << "the RT side being absent is an answer, not an error";
    EXPECT_EQ(json::parse(status.body)["rt"]["state"], "disconnected");
    EXPECT_EQ(json::parse(http_exchange(daemon.port(), "GET", "/api/v1/version").body)["api"],
              "v1");
}

TEST(Daemon, FindsTheRtSideWhenItAppearsAfterTheDaemon) {
    const DaemonOptions options = local_options();
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    webhmi::bridge::SharedRegion region;
    ASSERT_TRUE(webhmi::bridge::SharedRegion::create(options.region.c_str(),
                                                     webhmi::bridge::CreateOptions(), &region)
                    .ok());
    webhmi::rt_sim::Config sim_config;
    sim_config.period_us = 1000;
    webhmi::rt_sim::RtSimulator simulator(&region, sim_config);
    std::atomic<bool> stop{false};
    std::thread rt([&] { simulator.run(stop, 0); });

    json state;
    for (int i = 0; i < 100 && state["rt"]["state"] != "ok"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        state = json::parse(http_exchange(daemon.port(), "GET", "/api/v1/status").body);
    }
    EXPECT_EQ(state["rt"]["state"], "ok") << state.dump();
    stop.store(true);
    rt.join();
}

TEST(Daemon, ServesTheFrontEndNextToTheApi) {
    const TempTree tree;
    tree.write_site("index.html", "<html>hmi</html>");
    tree.write_site("app.js", "console.log(1)");
    DaemonOptions options = local_options();
    options.static_dir    = tree.site().string();

    std::vector<std::string> log;
    Daemon daemon([&log](const std::string& line) { log.push_back(line); });
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/").body, "<html>hmi</html>");
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/app.js").status, 200);
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200);
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/nothing").status, 404);
    EXPECT_EQ(http_exchange(daemon.port(), "POST", "/api/v1/status").status, 405)
        << "an API path with the wrong method is not turned into a file lookup";
    ASSERT_FALSE(log.empty());
    EXPECT_NE(log[0].find("2 files"), std::string::npos) << log[0];
}

TEST(Daemon, WithoutAFrontEndOnlyTheApiAnswers) {
    Daemon daemon;
    ASSERT_TRUE(daemon.start(local_options(), nullptr));
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/").status, 404);
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/index.html").status, 404);
}

TEST(Daemon, TheLimitsOfTheChainApplyToTheRealServer) {
    Daemon daemon;
    ASSERT_TRUE(daemon.start(local_options(), nullptr));
    // Seventy headers are within what the HTTP library takes, so a 431 is the
    // application's own limit, and shows the chain is in front of the router.
    std::string headers;
    for (int i = 0; i < 70; ++i) {
        headers += "X-H" + std::to_string(i) + ": v\r\n";
    }
    const auto r = http_exchange(daemon.port(), "GET", "/api/v1/health", headers);
    EXPECT_EQ(r.status, 431);
    EXPECT_NE(r.body.find("headers_too_large"), std::string::npos);
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200);
}

TEST(Daemon, TheStaleLimitComesFromTheOptions) {
    DaemonOptions strict  = local_options();
    strict.stale_after_ms = 50;
    DaemonOptions lax     = local_options();
    lax.region            = strict.region;  // the same RT side, read by two daemons
    lax.stale_after_ms    = 60000;
    Daemon strict_daemon;
    Daemon lax_daemon;
    ASSERT_TRUE(strict_daemon.start(strict, nullptr));
    ASSERT_TRUE(lax_daemon.start(lax, nullptr));

    webhmi::bridge::SharedRegion region;
    ASSERT_TRUE(webhmi::bridge::SharedRegion::create(strict.region.c_str(),
                                                     webhmi::bridge::CreateOptions(), &region)
                    .ok());
    webhmi::rt_sim::RtSimulator simulator(&region, webhmi::rt_sim::Config());
    simulator.step(webhmi::bridge::monotonic_ns(), 0);  // one status, then silence

    // Within a second the one status is far older than 50 ms and far younger than
    // a minute: each daemon judges it by its own limit.
    json strict_state;
    json lax_state;
    for (int i = 0; i < 100 && strict_state["rt"]["state"] != "stale"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        strict_state =
            json::parse(http_exchange(strict_daemon.port(), "GET", "/api/v1/status").body);
    }
    lax_state = json::parse(http_exchange(lax_daemon.port(), "GET", "/api/v1/status").body);
    EXPECT_EQ(strict_state["rt"]["state"], "stale") << strict_state.dump();
    EXPECT_EQ(lax_state["rt"]["state"], "ok") << lax_state.dump();
}

// What an authenticator refuses is refused everywhere: the API and the front end
// alike, and only after the cheap checks of the limits.
namespace {

class CountingDenier final : public http::IAuthenticator {
public:
    http::AuthResult check(const http::Request& /*request*/) override {
        ++calls;
        return http::AuthResult::unauthorized("Bearer");
    }
    std::atomic<int> calls{0};
};

}  // namespace

TEST(Daemon, ThroughTheChainAnAuthenticatorProtectsTheApiAndTheFrontEndAlike) {
    const TempTree tree;
    tree.write_site("index.html", "<html>hmi</html>");
    DaemonOptions options = local_options();
    options.static_dir    = tree.site().string();
    options.auth          = "deny";

    CountingDenier denier;
    // The factory hands out one authenticator that outlives the daemon.
    struct Borrowed final : http::IAuthenticator {
        explicit Borrowed(http::IAuthenticator* inner) : target(inner) {}
        http::AuthResult check(const http::Request& request) override {
            return target->check(request);
        }
        http::IAuthenticator* target;
    };
    Daemon daemon(
        Daemon::Log(),
        [&denier](const std::string&, std::string*) -> std::unique_ptr<http::IAuthenticator> {
            return std::make_unique<Borrowed>(&denier);
        });
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    for (const char* path : {"/api/v1/health", "/api/v1/status", "/", "/index.html", "/nothing"}) {
        const auto r = http_exchange(daemon.port(), "GET", path);
        EXPECT_EQ(r.status, 401) << path;
        EXPECT_EQ(r.header("WWW-Authenticate"), "Bearer") << path;
        EXPECT_EQ(r.body.find("hmi"), std::string::npos) << "nothing of the page leaks: " << path;
    }
    EXPECT_EQ(denier.calls.load(), 5);

    std::string headers;
    for (int i = 0; i < 70; ++i) {
        headers += "X-H" + std::to_string(i) + ": v\r\n";
    }
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/", headers).status, 431);
    EXPECT_EQ(denier.calls.load(), 5)
        << "a request refused by the limits is not shown to the authenticator";
}

// ---- what refuses it, and leaves nothing running -------------------------------------

TEST(Daemon, ABadRegionNameIsRefusedAtStartNotFoundMissingForEver) {
    for (const char* name : {"webhmi", "", "/", "/a/b", "/a b", "/..", "/a;b"}) {
        DaemonOptions options = local_options();
        options.region        = name;
        Daemon daemon;
        std::string error;
        EXPECT_FALSE(daemon.start(options, &error)) << "'" << name << "'";
        EXPECT_NE(error.find("region name"), std::string::npos) << error;
        EXPECT_FALSE(daemon.running());
    }
}

TEST(Daemon, AnAuthenticationModeThatDoesNotExistStopsTheStart) {
    DaemonOptions options = local_options();
    options.auth          = "basic";
    Daemon daemon;
    std::string error;
    EXPECT_FALSE(daemon.start(options, &error));
    EXPECT_NE(error.find("'basic'"), std::string::npos) << error;
    EXPECT_FALSE(daemon.running()) << "never running open when protection was asked for";
}

TEST(Daemon, AFrontEndThatCannotBeLoadedStopsTheStart) {
    const TempTree tree;  // an empty directory
    DaemonOptions options = local_options();
    options.static_dir    = tree.site().string();
    Daemon daemon;
    std::string error;
    EXPECT_FALSE(daemon.start(options, &error));
    EXPECT_NE(error.find("nothing to serve"), std::string::npos) << error;

    options.static_dir = (tree.site() / "missing").string();
    EXPECT_FALSE(daemon.start(options, &error));
    EXPECT_NE(error.find("missing"), std::string::npos) << error;
    EXPECT_FALSE(daemon.running());
}

TEST(Daemon, APortThatIsTakenStopsTheStartAndTheOtherServerIsUnharmed) {
    Daemon first;
    ASSERT_TRUE(first.start(local_options(), nullptr));

    DaemonOptions options = local_options();
    options.port          = first.port();
    Daemon second;
    std::string error;
    EXPECT_FALSE(second.start(options, &error));
    EXPECT_NE(error.find(std::to_string(first.port())), std::string::npos) << error;
    EXPECT_FALSE(second.running());
    EXPECT_EQ(http_exchange(first.port(), "GET", "/api/v1/health").status, 200);
}

TEST(Daemon, AFailedStartCanBeRetriedWithBetterOptions) {
    Daemon daemon;
    DaemonOptions options = local_options();
    options.auth          = "nope";
    EXPECT_FALSE(daemon.start(options, nullptr));
    options.auth = "none";
    EXPECT_TRUE(daemon.start(options, nullptr));
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200);
}

TEST(Daemon, StartingTwiceIsRefusedAndStoppingIsRepeatable) {
    Daemon daemon;
    ASSERT_TRUE(daemon.start(local_options(), nullptr));
    std::string error;
    EXPECT_FALSE(daemon.start(local_options(), &error));
    EXPECT_NE(error.find("already"), std::string::npos) << error;
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200)
        << "the refused second start did not disturb the first";

    const std::uint16_t port = daemon.port();
    daemon.stop();
    daemon.stop();
    EXPECT_FALSE(daemon.running());
    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 0) << "nothing listens any more";

    EXPECT_TRUE(daemon.start(local_options(), nullptr)) << "and it can be started again";
}

TEST(Daemon, DestroyingItStopsIt) {
    std::uint16_t port = 0;
    {
        Daemon daemon;
        ASSERT_TRUE(daemon.start(local_options(), nullptr));
        port = daemon.port();
    }
    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 0);
}
