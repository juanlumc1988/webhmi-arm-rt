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

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rt_sim/rt_sim.h"
#include "tcp_client.h"
#include "temp_tree.h"
#include "webhmi/bridge/clock.h"
#include "webhmi/bridge/shm_region.h"
#include "webhmi/config/config.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/types.h"
#include "webhmi/platform/fake_os_resources.h"
#include "webhmi/platform/os_resources.h"
#include "webhmi/security/password.h"

using nlohmann::json;
using namespace webhmi::daemon;  // NOLINT(google-build-using-namespace)
namespace config   = webhmi::config;
namespace http     = webhmi::http;
namespace platform = webhmi::platform;
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::TempTree;

namespace {

std::string unique_region() {
    static std::atomic<int> counter{0};
    return "/webhmi-daemon-" + std::to_string(::getpid()) + "-" + std::to_string(counter++);
}

config::Config local_config() {
    config::Config c = config::load_profile("shared").config;
    c.server.port    = 0;
    c.bridge.region  = unique_region();
    return c;
}

}  // namespace

TEST(Daemon, StartsAndServesTheApiWithNoRtSideAtAll) {
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(local_config(), &error)) << error;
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
    const config::Config options = local_config();
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    webhmi::bridge::SharedRegion region;
    ASSERT_TRUE(webhmi::bridge::SharedRegion::create(options.bridge.region.c_str(),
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
    config::Config options      = local_config();
    options.frontend.static_dir = tree.site().string();

    std::vector<std::string> log;
    Daemon::Dependencies dependencies;
    dependencies.log = [&log](config::LogLevel, const std::string& line) { log.push_back(line); };
    Daemon daemon(std::move(dependencies));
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
    ASSERT_TRUE(daemon.start(local_config(), nullptr));
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/").status, 404);
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/index.html").status, 404);
}

TEST(Daemon, TheLimitsOfTheChainApplyToTheRealServer) {
    Daemon daemon;
    ASSERT_TRUE(daemon.start(local_config(), nullptr));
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
    config::Config strict        = local_config();
    strict.bridge.stale_after_ms = 50;
    config::Config lax           = local_config();
    lax.bridge.region            = strict.bridge.region;  // the same RT side, read by two daemons
    lax.bridge.stale_after_ms    = 60000;
    Daemon strict_daemon;
    Daemon lax_daemon;
    ASSERT_TRUE(strict_daemon.start(strict, nullptr));
    ASSERT_TRUE(lax_daemon.start(lax, nullptr));

    webhmi::bridge::SharedRegion region;
    ASSERT_TRUE(webhmi::bridge::SharedRegion::create(strict.bridge.region.c_str(),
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
    config::Config options      = local_config();
    options.frontend.static_dir = tree.site().string();
    options.auth.mode           = "deny";

    CountingDenier denier;
    // The factory hands out one authenticator that outlives the daemon.
    struct Borrowed final : http::IAuthenticator {
        explicit Borrowed(http::IAuthenticator* inner) : target(inner) {}
        http::AuthResult check(const http::Request& request) override {
            return target->check(request);
        }
        http::IAuthenticator* target;
    };
    Daemon::Dependencies dependencies;
    dependencies.auth_factory = [&denier](const std::string&, webhmi::security::Role,
                                          std::string*) -> std::unique_ptr<http::IAuthenticator> {
        return std::make_unique<Borrowed>(&denier);
    };
    Daemon daemon(std::move(dependencies));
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
        config::Config options = local_config();
        options.bridge.region  = name;
        Daemon daemon;
        std::string error;
        EXPECT_FALSE(daemon.start(options, &error)) << "'" << name << "'";
        EXPECT_NE(error.find("region name"), std::string::npos) << error;
        EXPECT_FALSE(daemon.running());
    }
}

TEST(Daemon, AnAuthenticationModeThatDoesNotExistStopsTheStart) {
    config::Config options = local_config();
    options.auth.mode      = "basic";
    Daemon daemon;
    std::string error;
    EXPECT_FALSE(daemon.start(options, &error));
    EXPECT_NE(error.find("'basic'"), std::string::npos) << error;
    EXPECT_FALSE(daemon.running()) << "never running open when protection was asked for";
}

namespace {

// A credentials file with two users, whose passwords are "ana-password-1" and "bob-password-1",
// made with the least work the format allows so that the tests do not wait for the hash.
std::string write_credentials(const TempTree& tree, mode_t mode = 0600) {
    const auto line = [](const char* user, const char* password, const char* role) {
        webhmi::security::PasswordHash hash;
        EXPECT_TRUE(webhmi::security::make_password_hash(password, 100000, &hash));
        return std::string(user) + ":" + webhmi::security::format_password_hash(hash) + ":" + role +
               "\n";
    };
    // The hashes are made once: each is the work of a login, and nothing here is about them.
    static const std::string kUsers =
        line("ana", "ana-password-1", "operator") + line("bob", "bob-password-1", "viewer");
    TempTree::write(tree.outside(), "credentials", kUsers);
    const std::string path = (tree.outside() / "credentials").string();
    EXPECT_EQ(::chmod(path.c_str(), mode), 0);
    return path;
}

std::string login_body(const char* user, const char* password) {
    return json{{"user", user}, {"password", password}}.dump();
}

// The `Cookie` header that a login's answer gives; "" if it sets none.
std::string cookie_header(const webhmi::testing_support::HttpResult& login) {
    const std::string set = login.header("Set-Cookie");
    return set == "<absent>" ? "" : "Cookie: " + set.substr(0, set.find(';')) + "\r\n";
}

}  // namespace

TEST(Daemon, InPasswordModeTheApiNeedsASessionAndThePageDoesNot) {
    const TempTree tree;
    tree.write_site("index.html", "<html>hmi</html>");
    config::Config options        = local_config();
    options.frontend.static_dir   = tree.site().string();
    options.auth.mode             = "password";
    options.auth.credentials_file = write_credentials(tree);

    std::vector<std::string> log;
    Daemon::Dependencies dependencies;
    dependencies.log = [&log](config::LogLevel, const std::string& line) { log.push_back(line); };
    Daemon daemon(std::move(dependencies));
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    const std::uint16_t port = daemon.port();

    // Open to anyone: the page that has the login form, and the probe.
    EXPECT_EQ(http_exchange(port, "GET", "/").body, "<html>hmi</html>");
    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 200);
    // Not to anyone: the rest of the API, whatever the method, and what does not exist.
    for (const char* path : {"/api/v1/status", "/api/v1/version", "/api/v1/auth/session",
                             "/api/v1/telemetry", "/api/v1/nothing"}) {
        EXPECT_EQ(http_exchange(port, "GET", path).status, 401) << path;
    }
    EXPECT_EQ(http_exchange(port, "POST", "/api/v1/auth/logout").status, 401);

    const auto wrong =
        http_exchange(port, "POST", "/api/v1/auth/login", "", login_body("ana", "not-it"));
    EXPECT_EQ(wrong.status, 401) << wrong.raw;
    EXPECT_EQ(wrong.header("Set-Cookie"), "<absent>");

    const auto ana =
        http_exchange(port, "POST", "/api/v1/auth/login", "", login_body("ana", "ana-password-1"));
    ASSERT_EQ(ana.status, 200) << ana.raw;
    const std::string cookie = cookie_header(ana);
    ASSERT_FALSE(cookie.empty()) << ana.raw;
    EXPECT_NE(ana.header("Set-Cookie").find("HttpOnly"), std::string::npos);
    EXPECT_NE(ana.header("Set-Cookie").find("SameSite=Strict"), std::string::npos);

    const auto status = http_exchange(port, "GET", "/api/v1/status", cookie);
    EXPECT_EQ(status.status, 200) << status.raw;
    const auto who = http_exchange(port, "GET", "/api/v1/auth/session", cookie);
    ASSERT_EQ(who.status, 200);
    EXPECT_EQ(json::parse(who.body)["user"], "ana");
    EXPECT_EQ(json::parse(who.body)["role"], "operator");
    EXPECT_EQ(json::parse(who.body)["auth"], "password");

    EXPECT_EQ(http_exchange(port, "POST", "/api/v1/auth/logout", cookie).status, 200);
    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/status", cookie).status, 401)
        << "a cookie that logged out is of no use";

    const auto bob =
        http_exchange(port, "POST", "/api/v1/auth/login", "", login_body("bob", "bob-password-1"));
    ASSERT_EQ(bob.status, 200) << bob.raw;
    EXPECT_EQ(
        json::parse(
            http_exchange(port, "GET", "/api/v1/auth/session", cookie_header(bob)).body)["role"],
        "viewer");

    // Neither a password nor a hash goes to the log.
    for (const std::string& line : log) {
        EXPECT_EQ(line.find("password-1"), std::string::npos) << line;
        EXPECT_EQ(line.find("pbkdf2"), std::string::npos) << line;
    }
}

TEST(Daemon, WithoutLoginTheSessionRouteSaysSoAndNothingElseOfTheAuthExists) {
    config::Config options      = local_config();
    options.auth.anonymous_role = "operator";
    Daemon daemon;
    ASSERT_TRUE(daemon.start(options, nullptr));

    const auto who = http_exchange(daemon.port(), "GET", "/api/v1/auth/session");
    ASSERT_EQ(who.status, 200) << who.raw;
    const json body = json::parse(who.body);
    EXPECT_EQ(body["auth"], "none");
    EXPECT_EQ(body["user"], "");
    EXPECT_EQ(body["role"], "operator") << "the anonymous role is what every request has";
    EXPECT_EQ(body["idle_timeout_s"], 0);
    EXPECT_EQ(http_exchange(daemon.port(), "POST", "/api/v1/auth/login", "",
                            login_body("ana", "ana-password-1"))
                  .status,
              404)
        << "there is no login to make";
    EXPECT_EQ(http_exchange(daemon.port(), "POST", "/api/v1/auth/logout").status, 404);
}

TEST(Daemon, PasswordModeNeedsUsableCredentialsOrItDoesNotStart) {
    const TempTree tree;
    const std::string good = write_credentials(tree);

    const auto starts = [](const config::Config& options, std::string* error) {
        Daemon daemon;
        const bool ok = daemon.start(options, error);
        EXPECT_EQ(daemon.running(), ok);
        return ok;
    };
    config::Config options = local_config();
    options.auth.mode      = "password";

    std::string error;
    options.auth.credentials_file = good;
    EXPECT_TRUE(starts(options, &error)) << error;

    // Never running open when protection was asked for.
    options.auth.credentials_file = "";
    EXPECT_FALSE(starts(options, &error));
    EXPECT_FALSE(error.empty());

    options.auth.credentials_file = (tree.outside() / "missing").string();
    EXPECT_FALSE(starts(options, &error));
    EXPECT_NE(error.find("missing"), std::string::npos) << error;

    options.auth.credentials_file = write_credentials(tree, 0644);
    EXPECT_FALSE(starts(options, &error)) << "a file that others can read";
    EXPECT_NE(error.find("credentials"), std::string::npos) << error;

    TempTree::write(tree.outside(), "empty", "");
    ASSERT_EQ(::chmod((tree.outside() / "empty").string().c_str(), 0600), 0);
    options.auth.credentials_file = (tree.outside() / "empty").string();
    EXPECT_FALSE(starts(options, &error)) << "a file with no user";
}

TEST(Daemon, AFrontEndThatCannotBeLoadedStopsTheStart) {
    const TempTree tree;  // an empty directory
    config::Config options      = local_config();
    options.frontend.static_dir = tree.site().string();
    Daemon daemon;
    std::string error;
    EXPECT_FALSE(daemon.start(options, &error));
    EXPECT_NE(error.find("nothing to serve"), std::string::npos) << error;

    options.frontend.static_dir = (tree.site() / "missing").string();
    EXPECT_FALSE(daemon.start(options, &error));
    EXPECT_NE(error.find("missing"), std::string::npos) << error;
    EXPECT_FALSE(daemon.running());
}

TEST(Daemon, APortThatIsTakenStopsTheStartAndTheOtherServerIsUnharmed) {
    Daemon first;
    ASSERT_TRUE(first.start(local_config(), nullptr));

    config::Config options = local_config();
    options.server.port    = first.port();
    Daemon second;
    std::string error;
    EXPECT_FALSE(second.start(options, &error));
    EXPECT_NE(error.find(std::to_string(first.port())), std::string::npos) << error;
    EXPECT_FALSE(second.running());
    EXPECT_EQ(http_exchange(first.port(), "GET", "/api/v1/health").status, 200);
}

TEST(Daemon, AFailedStartCanBeRetriedWithBetterOptions) {
    Daemon daemon;
    config::Config options = local_config();
    options.auth.mode      = "nope";
    EXPECT_FALSE(daemon.start(options, nullptr));
    options.auth.mode = "none";
    EXPECT_TRUE(daemon.start(options, nullptr));
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200);
}

TEST(Daemon, StartingTwiceIsRefusedAndStoppingIsRepeatable) {
    Daemon daemon;
    ASSERT_TRUE(daemon.start(local_config(), nullptr));
    std::string error;
    EXPECT_FALSE(daemon.start(local_config(), &error));
    EXPECT_NE(error.find("already"), std::string::npos) << error;
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200)
        << "the refused second start did not disturb the first";

    const std::uint16_t port = daemon.port();
    daemon.stop();
    daemon.stop();
    EXPECT_FALSE(daemon.running());
    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 0) << "nothing listens any more";

    EXPECT_TRUE(daemon.start(local_config(), nullptr)) << "and it can be started again";
}

TEST(Daemon, DestroyingItStopsIt) {
    std::uint16_t port = 0;
    {
        Daemon daemon;
        ASSERT_TRUE(daemon.start(local_config(), nullptr));
        port = daemon.port();
    }
    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 0);
}

// ---- the resource settings: applied first, and a failure stops the start ------------

namespace {

// A fake that also says whether the daemon was already serving when each call came.
class WatchingOs final : public platform::IOsResources {
public:
    platform::Result set_cpu_affinity(const std::vector<std::uint32_t>& cpus) override {
        note();
        return inner.set_cpu_affinity(cpus);
    }
    platform::Result set_scheduler(platform::SchedulerPolicy policy) override {
        note();
        return inner.set_scheduler(policy);
    }
    platform::Result set_nice(int nice) override {
        note();
        return inner.set_nice(nice);
    }
    platform::Result lock_memory(bool include_future) override {
        note();
        return inner.lock_memory(include_future);
    }
    platform::Result set_thread_stack(std::uint64_t bytes) override {
        note();
        return inner.set_thread_stack(bytes);
    }
    platform::Result set_limit(platform::Limit limit, std::uint64_t value) override {
        note();
        return inner.set_limit(limit, value);
    }

    void note() {
        ++calls;
        if (daemon != nullptr && daemon->running()) {
            ++calls_while_serving;
        }
    }

    platform::FakeOsResources inner;
    const Daemon* daemon    = nullptr;
    int calls               = 0;
    int calls_while_serving = 0;
};

}  // namespace

TEST(DaemonResources, AreAppliedInTheOrderOfTheContractAndBeforeTheServerExists) {
    config::Config options         = local_config();  // the shared profile: 2 threads, 4 WebSockets
    options.resources.cpu_affinity = {2, 3};
    // Above the floor of that profile: (2 + 4 + 3) * 8 + 8 = 80 MiB.
    options.resources.memory_limit_bytes = std::uint64_t{96} * 1024 * 1024;
    options.resources.scheduler          = config::SchedulerPolicy::kBatch;
    options.resources.nice               = 12;

    WatchingOs os;
    std::vector<std::string> log;
    Daemon::Dependencies dependencies;
    dependencies.os  = &os;
    dependencies.log = [&log](config::LogLevel, const std::string& line) { log.push_back(line); };
    Daemon daemon(std::move(dependencies));
    os.daemon = &daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    const std::vector<std::string> expected = {
        "set_limit(open_files,80)", "set_limit(data,100663296)", "set_thread_stack(8388608)",
        "set_cpu_affinity(2,3)",    "set_scheduler(batch)",      "set_nice(12)"};
    EXPECT_EQ(os.inner.calls(), expected);
    EXPECT_EQ(os.calls_while_serving, 0)
        << "the threads of the server inherit what is applied, so it comes before them";
    EXPECT_TRUE(daemon.running());
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200);

    // What was applied is in the log, for whoever looks at why the process behaves as it does.
    ASSERT_GE(log.size(), 6U);
    EXPECT_EQ(log[0], "applied: open files 80");
    EXPECT_EQ(log[2], "applied: thread stacks 8388608 bytes");
    EXPECT_EQ(log[5], "applied: nice 12");
}

TEST(DaemonResources, WhatTheProfileDoesNotSetIsNotAskedFor) {
    WatchingOs os;
    Daemon::Dependencies dependencies;
    dependencies.os = &os;
    Daemon daemon(std::move(dependencies));
    std::string error;
    ASSERT_TRUE(daemon.start(local_config(), &error)) << error;

    const std::vector<std::string> expected = {"set_limit(open_files,80)",
                                               "set_thread_stack(8388608)", "set_scheduler(other)",
                                               "set_nice(10)"};
    EXPECT_EQ(os.inner.calls(), expected) << "no CPUs and no memory limit were configured";
}

TEST(DaemonResources, AFailureStopsTheStartAtThatStepAndNothingRuns) {
    struct Case {
        const char* call;
        const char* said;
        std::size_t calls_made;  // the failed one counts: it was asked
    };
    for (const Case& c :
         {Case{"set_limit", "open files 80", 1},
          Case{"set_thread_stack", "thread stacks 8388608 bytes", 2},
          Case{"set_scheduler", "scheduler other", 3}, Case{"set_nice", "nice 10", 4}}) {
        WatchingOs os;
        os.inner.fail(c.call, "refused for the test");
        Daemon::Dependencies dependencies;
        dependencies.os = &os;
        Daemon daemon(std::move(dependencies));
        std::string error;
        EXPECT_FALSE(daemon.start(local_config(), &error)) << c.call;
        EXPECT_NE(error.find("cannot apply the resource settings"), std::string::npos) << error;
        EXPECT_NE(error.find(std::string(c.said) + ": refused for the test"), std::string::npos)
            << error;
        EXPECT_EQ(os.inner.calls().size(), c.calls_made)
            << c.call << ": the steps after the failure are not tried";
        EXPECT_FALSE(daemon.running())
            << "a daemon that could not be limited does not run unlimited";
    }
}

TEST(DaemonResources, ASettingThatFailsIsNotLoggedAsApplied) {
    WatchingOs os;
    os.inner.fail("set_scheduler", "refused for the test");
    std::vector<std::string> log;
    Daemon::Dependencies dependencies;
    dependencies.os  = &os;
    dependencies.log = [&log](config::LogLevel, const std::string& line) { log.push_back(line); };
    Daemon daemon(std::move(dependencies));
    EXPECT_FALSE(daemon.start(local_config(), nullptr));
    ASSERT_EQ(log.size(), 2U) << "only the first two steps were applied";
    EXPECT_EQ(log[0], "applied: open files 80");
    EXPECT_EQ(log[1], "applied: thread stacks 8388608 bytes");
}

TEST(DaemonResources, ARetryAfterAFailedApplyStartsWhenTheCauseIsGone) {
    WatchingOs failing;
    failing.inner.fail("set_nice", "refused for the test");
    Daemon::Dependencies first;
    first.os = &failing;
    Daemon daemon(std::move(first));
    EXPECT_FALSE(daemon.start(local_config(), nullptr));

    // A daemon takes its dependencies once; a new one with a working OS starts.
    WatchingOs working;
    Daemon::Dependencies second;
    second.os = &working;
    Daemon again(std::move(second));
    EXPECT_TRUE(again.start(local_config(), nullptr));
    EXPECT_EQ(working.inner.calls().size(), 4U);
}

TEST(DaemonResources, AnInvalidConfigurationIsRefusedBeforeAnythingIsApplied) {
    config::Config options = local_config();
    options.server.threads = 0;  // out of its range
    WatchingOs os;
    Daemon::Dependencies dependencies;
    dependencies.os = &os;
    Daemon daemon(std::move(dependencies));
    std::string error;
    EXPECT_FALSE(daemon.start(options, &error));
    EXPECT_NE(error.find("not valid"), std::string::npos) << error;
    EXPECT_EQ(os.calls, 0)
        << "limits are never put on the process for a configuration that is refused";
}
