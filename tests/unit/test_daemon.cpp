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
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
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
#include "webhmi/security/role.h"
#include "ws_client.h"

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
std::string write_credentials(const TempTree& tree, unsigned int mode = 0600U) {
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

const char* const kJson = "Content-Type: application/json\r\n";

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
        http_exchange(port, "POST", "/api/v1/auth/login", kJson, login_body("ana", "not-it"));
    EXPECT_EQ(wrong.status, 401) << wrong.raw;
    EXPECT_EQ(wrong.header("Set-Cookie"), "<absent>");

    const auto ana = http_exchange(port, "POST", "/api/v1/auth/login", kJson,
                                   login_body("ana", "ana-password-1"));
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

    const auto bob = http_exchange(port, "POST", "/api/v1/auth/login", kJson,
                                   login_body("bob", "bob-password-1"));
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

namespace {

// The users of a file, with hashes that are only of the right shape: for the tests that put a
// quick check of the password in the place of the real one.
std::string write_fake_credentials(const TempTree& tree) {
    const std::string hash =
        "pbkdf2-sha256$100000$" + std::string(22, 'A') + "$" + std::string(43, 'A');
    TempTree::write(tree.outside(), "credentials", "ana:" + hash + ":operator\n");
    const std::string path = (tree.outside() / "credentials").string();
    EXPECT_EQ(::chmod(path.c_str(), 0600), 0);
    return path;
}

Daemon::Dependencies quick_passwords() {
    Daemon::Dependencies dependencies;
    dependencies.verify_password = [](std::string_view password,
                                      const webhmi::security::PasswordHash&) {
        return password == "ana-password-1";
    };
    return dependencies;
}

// A request as it is written on the wire, so that a test chooses every header, Host included.
webhmi::testing_support::HttpResult raw(std::uint16_t port, const std::string& request_line,
                                        const std::string& headers = "Host: localhost\r\n",
                                        const std::string& body    = "") {
    webhmi::testing_support::TcpClient client;
    if (!client.connect_to(port)) {
        return {};
    }
    std::string text = request_line + " HTTP/1.1\r\n" + headers + "Connection: close\r\n";
    if (!body.empty()) {
        text += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    text += "\r\n" + body;
    if (!client.send_all(text)) {
        return {};
    }
    return webhmi::testing_support::parse_response(client.read_until_close(3000));
}

const char* const kJsonHeaders = "Host: localhost\r\nContent-Type: application/json\r\n";

}  // namespace

TEST(Daemon, EveryAnswerHasTheSecurityHeadersAndNoneAllowsAnotherSite) {
    const TempTree tree;
    tree.write_site("index.html", "<html>hmi</html>");
    config::Config options        = local_config();
    options.frontend.static_dir   = tree.site().string();
    options.auth.mode             = "password";
    options.auth.credentials_file = write_fake_credentials(tree);
    Daemon daemon(quick_passwords());
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;

    const struct {
        const char* line;
        const char* headers;
        int status;
    } requests[] = {
        {"GET /api/v1/health", "Host: localhost\r\n", 200},     // the API
        {"GET /api/v1/status", "Host: localhost\r\n", 401},     // refused by the login
        {"POST /api/v1/health", "Host: localhost\r\n", 401},    // ... for any method
        {"GET /", "Host: localhost\r\n", 200},                  // the page
        {"GET /nothing.js", "Host: localhost\r\n", 404},        // a page that is not there
        {"GET /api/v1/%zz", "Host: localhost\r\n", 401},        // an API path: login first
        {"GET /api/v1/status", "Host: evil.example\r\n", 403},  // refused by the Host check
        {"OPTIONS /api/v1/status",                              // a preflight
         "Host: localhost\r\nOrigin: http://evil.example\r\n"
         "Access-Control-Request-Method: POST\r\n",
         403},
        {"GET /api/v1/health", "Host: localhost\r\nContent-Length: 0\r\nX-A: b\r\n", 200},
    };
    for (const auto& r : requests) {
        const auto answer = raw(daemon.port(), r.line, r.headers);
        ASSERT_TRUE(answer.parsed) << r.line;
        EXPECT_EQ(answer.status, r.status) << r.line << "\n" << answer.raw;
        EXPECT_NE(answer.header("Content-Security-Policy").find("default-src 'none'"),
                  std::string::npos)
            << r.line << " " << answer.status;
        EXPECT_EQ(answer.header("X-Content-Type-Options"), "nosniff") << r.line;
        EXPECT_EQ(answer.header("X-Frame-Options"), "DENY") << r.line;
        EXPECT_EQ(answer.header("Referrer-Policy"), "no-referrer") << r.line;
        EXPECT_EQ(answer.header("Cross-Origin-Resource-Policy"), "same-origin") << r.line;
        EXPECT_EQ(answer.header("Strict-Transport-Security"), "<absent>") << r.line;
        for (const auto& h : answer.headers) {
            EXPECT_FALSE(webhmi::http::equals_ignore_case(h.first.substr(0, 15), "Access-Control-"))
                << r.line << ": " << h.first;
        }
    }
}

TEST(Daemon, ARequestMadeForAnotherSiteIsRefusedBeforeAnyLoginIsLookedAt) {
    const TempTree tree;
    tree.write_site("index.html", "<html>hmi</html>");
    config::Config options        = local_config();
    options.frontend.static_dir   = tree.site().string();
    options.auth.mode             = "password";
    options.auth.credentials_file = write_fake_credentials(tree);
    Daemon daemon(quick_passwords());
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    const std::uint16_t port = daemon.port();
    const std::string login  = login_body("ana", "ana-password-1");

    // DNS rebinding: the page of another name that points at this address.
    for (const char* path : {"/", "/api/v1/health", "/api/v1/auth/session"}) {
        const auto r = raw(port, std::string("GET ") + path, "Host: rebind.example:8080\r\n");
        EXPECT_EQ(r.status, 403) << path;
        EXPECT_NE(r.body.find("host_not_allowed"), std::string::npos) << r.body;
    }
    // A form or a script of another site, with the right password and no matter what.
    const auto foreign = raw(port, "POST /api/v1/auth/login",
                             std::string(kJsonHeaders) + "Origin: http://evil.example\r\n", login);
    EXPECT_EQ(foreign.status, 403) << foreign.raw;
    EXPECT_NE(foreign.body.find("origin_not_allowed"), std::string::npos);
    EXPECT_EQ(foreign.header("Set-Cookie"), "<absent>");
    EXPECT_EQ(
        raw(port, "POST /api/v1/auth/login", std::string(kJsonHeaders) + "Origin: null\r\n", login)
            .status,
        403);
    // A form cannot say it is JSON.
    const auto form =
        raw(port, "POST /api/v1/auth/login",
            "Host: localhost\r\nContent-Type: application/x-www-form-urlencoded\r\n", login);
    EXPECT_EQ(form.status, 415) << form.raw;
    EXPECT_EQ(raw(port, "POST /api/v1/auth/login", "Host: localhost\r\n", login).status, 415);
    // The page itself, and a script that is not a browser, are let through.
    const auto own = raw(port, "POST /api/v1/auth/login",
                         std::string(kJsonHeaders) + "Origin: http://localhost\r\n", login);
    EXPECT_EQ(own.status, 200) << own.raw;
    EXPECT_EQ(raw(port, "POST /api/v1/auth/login", kJsonHeaders, login).status, 200);

    // A WebSocket from a page of another site, whose browser would send the cookie.
    const auto upgrade = raw(port, "GET /api/v1/telemetry",
                             "Host: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                             "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                             "Sec-WebSocket-Version: 13\r\nOrigin: http://evil.example\r\n");
    EXPECT_EQ(upgrade.status, 403) << upgrade.raw;
}

TEST(Daemon, ATelemetryConnectionBelongsToItsSessionAndEndsWithIt) {
    const TempTree tree;
    config::Config options        = local_config();
    options.auth.mode             = "password";
    options.auth.credentials_file = write_fake_credentials(tree);
    Daemon daemon(quick_passwords());
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    const std::uint16_t port = daemon.port();

    const auto in = http_exchange(port, "POST", "/api/v1/auth/login", kJson,
                                  login_body("ana", "ana-password-1"));
    ASSERT_EQ(in.status, 200) << in.raw;
    const std::string cookie = cookie_header(in);
    ASSERT_FALSE(cookie.empty());

    // Not without a session, and not with one that was never made.
    int status = 0;
    webhmi::testing_support::WsRawClient anonymous;
    EXPECT_FALSE(anonymous.open(port, "/api/v1/telemetry", &status));
    EXPECT_EQ(status, 401);
    webhmi::testing_support::WsRawClient forged;
    EXPECT_FALSE(forged.open(port, "/api/v1/telemetry", &status, nullptr,
                             "Cookie: webhmi_session=" + std::string(43, 'A') + "\r\n"));
    EXPECT_EQ(status, 401);

    webhmi::testing_support::WsRawClient client;
    ASSERT_TRUE(client.open(port, "/api/v1/telemetry", &status, nullptr, cookie)) << status;
    ASSERT_TRUE(client.send_text(R"({"v":1,"type":"ping","id":"a"})"));
    std::string got;
    ASSERT_TRUE(client.read_text(&got, 3000));
    EXPECT_NE(got.find("pong"), std::string::npos) << got;

    // Logging out ends the connection, with the reason the page shows.
    ASSERT_EQ(http_exchange(port, "POST", "/api/v1/auth/logout", cookie).status, 200);
    ASSERT_TRUE(client.wait_for_close(5000)) << "the sweep is once a second";
    EXPECT_EQ(client.close_code(), 1008);
    EXPECT_EQ(client.close_reason(), "session ended");

    // And the cookie of that session opens nothing any more.
    webhmi::testing_support::WsRawClient again;
    EXPECT_FALSE(again.open(port, "/api/v1/telemetry", &status, nullptr, cookie));
    EXPECT_EQ(status, 401);
}

TEST(Daemon, TheNamesAndOriginsOfTheConfigurationAreTheOnesServed) {
    config::Config options       = local_config();
    options.server.allowed_hosts = {"hmi.example"};
    options.auth.allowed_origins = {"https://hmi.example"};
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    const std::uint16_t port = daemon.port();
    EXPECT_EQ(raw(port, "GET /api/v1/health", "Host: hmi.example\r\n").status, 200);
    EXPECT_EQ(raw(port, "GET /api/v1/health", "Host: localhost\r\n").status, 403)
        << "a list replaces the default one";
    EXPECT_EQ(raw(port, "POST /api/v1/auth/logout",
                  "Host: hmi.example\r\nOrigin: https://hmi.example\r\n")
                  .status,
              404)
        << "the origin passes the guard (there is no such route in mode none)";
    EXPECT_EQ(raw(port, "POST /api/v1/auth/logout",
                  "Host: hmi.example\r\nOrigin: https://other.example\r\n")
                  .status,
              403);
}

namespace {

// Five wrong passwords from `forwarded_for`, then one more, as a client behind the proxy.
int sixth_login_status(bool trust, const std::string& first_client,
                       const std::string& sixth_client) {
    const TempTree tree;
    config::Config options             = local_config();
    options.auth.mode                  = "password";
    options.auth.credentials_file      = write_fake_credentials(tree);
    options.server.trust_forwarded_for = trust;
    Daemon daemon(quick_passwords());
    std::string error;
    EXPECT_TRUE(daemon.start(options, &error)) << error;
    const std::string wrong = login_body("ana", "not-it");
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(raw(daemon.port(), "POST /api/v1/auth/login",
                      std::string(kJsonHeaders) + "X-Forwarded-For: " + first_client + "\r\n",
                      wrong)
                      .status,
                  401);
    }
    return raw(daemon.port(), "POST /api/v1/auth/login",
               std::string(kJsonHeaders) + "X-Forwarded-For: " + sixth_client + "\r\n",
               login_body("ana", "ana-password-1"))
        .status;
}

}  // namespace

TEST(Daemon, BehindAProxyTheThrottleCountsTheClientAndNotTheProxy) {
    // Trusted: another client is another count, and what the client wrote first does not matter.
    EXPECT_EQ(sixth_login_status(true, "203.0.113.1", "203.0.113.1"), 429);
    EXPECT_EQ(sixth_login_status(true, "203.0.113.1", "203.0.113.2"), 200);
    EXPECT_EQ(sixth_login_status(true, "6.6.6.6, 203.0.113.1", "7.7.7.7, 203.0.113.1"), 429)
        << "the first entry is the client's to write";
    EXPECT_EQ(sixth_login_status(true, "203.0.113.1", "6.6.6.6, 203.0.113.2"), 200);
    // Not trusted (the default): the header is only a header, and all the clients are one.
    EXPECT_EQ(sixth_login_status(false, "203.0.113.1", "203.0.113.2"), 429);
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
    EXPECT_EQ(http_exchange(daemon.port(), "POST", "/api/v1/auth/login", kJson,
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

    options.auth.credentials_file = write_credentials(tree, 0644U);
    EXPECT_FALSE(starts(options, &error)) << "a file that others can read";
    EXPECT_NE(error.find("credentials"), std::string::npos) << error;

    TempTree::write(tree.outside(), "empty", "");
    ASSERT_EQ(::chmod((tree.outside() / "empty").string().c_str(), 0600), 0);
    options.auth.credentials_file = (tree.outside() / "empty").string();
    EXPECT_FALSE(starts(options, &error)) << "a file with no user";
}

// ---- the record of who asked what ------------------------------------------------------------

namespace {

// The lines the daemon wrote to its audit log, each of which has to be a JSON document.
std::vector<json> audit_lines(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<json> lines;
    std::string line;
    while (std::getline(in, line)) {
        lines.push_back(json::parse(line));
    }
    return lines;
}

std::string whole_file(const std::filesystem::path& path) {
    const std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

config::Config audited_config(const TempTree& tree) {
    config::Config options        = local_config();
    options.auth.mode             = "password";
    options.auth.credentials_file = write_fake_credentials(tree);
    options.audit.path            = (tree.site() / "audit.log").string();
    return options;
}

}  // namespace

namespace {

// What the record of a login, a refusal, a read and a logout has to say (see the test).
void expect_login_record(const std::vector<json>& lines) {
    ASSERT_EQ(lines.size(), 4U) << "the GET that was served is not a change, so it is not here";
    EXPECT_EQ(lines[0].at("path"), "/api/v1/status");
    EXPECT_EQ(lines[0].at("status"), 401);
    EXPECT_EQ(lines[0].at("user"), "");
    EXPECT_EQ(lines[1].at("path"), "/api/v1/auth/login");
    EXPECT_EQ(lines[1].at("status"), 401);
    EXPECT_EQ(lines[1].at("user"), "") << "who was refused is nobody";
    EXPECT_EQ(lines[2].at("path"), "/api/v1/auth/login");
    EXPECT_EQ(lines[2].at("status"), 200);
    EXPECT_EQ(lines[2].at("user"), "ana") << "the login names the session it made";
    EXPECT_EQ(lines[3].at("path"), "/api/v1/auth/logout");
    EXPECT_EQ(lines[3].at("user"), "ana") << "and the session found by its cookie";
    for (const json& line : lines) {
        EXPECT_EQ(line.at("addr"), "127.0.0.1");
    }
}

}  // namespace

TEST(Daemon, TheRecordSaysWhoLoggedInWhoWasRefusedAndNeverWhatTheyTyped) {
    const TempTree tree;
    const config::Config options = audited_config(tree);
    Daemon daemon(quick_passwords());
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    const std::uint16_t port = daemon.port();

    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/status").status, 401);
    EXPECT_EQ(http_exchange(port, "POST", "/api/v1/auth/login", kJson,
                            login_body("ana", "wrong-secret-9"))
                  .status,
              401);
    const auto in = http_exchange(port, "POST", "/api/v1/auth/login", kJson,
                                  login_body("ana", "ana-password-1"));
    ASSERT_EQ(in.status, 200) << in.raw;
    const std::string cookie = cookie_header(in);
    ASSERT_FALSE(cookie.empty());
    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/status", cookie).status, 200);
    EXPECT_EQ(http_exchange(port, "POST", "/api/v1/auth/logout", cookie).status, 200);
    daemon.stop();  // what was accepted is written before stop() returns

    expect_login_record(audit_lines(tree.site() / "audit.log"));

    const std::string text = whole_file(tree.site() / "audit.log");
    EXPECT_EQ(text.find("ana-password-1"), std::string::npos);
    EXPECT_EQ(text.find("wrong-secret-9"), std::string::npos);
    EXPECT_EQ(text.find(cookie.substr(cookie.find('=') + 1, 20)), std::string::npos)
        << "the cookie is a credential and is never written";
    EXPECT_EQ(daemon.audit_counters().written, 4U);
    EXPECT_EQ(daemon.audit_counters().dropped, 0U);
}

// ---- the command endpoint, through the whole chain and into a live RT side --------------------

namespace {

// A region with the simulator running on it, as the RT process would be, for as long as it lives.
class LiveRt {
public:
    explicit LiveRt(const std::string& region_name) {
        EXPECT_TRUE(webhmi::bridge::SharedRegion::create(region_name.c_str(),
                                                         webhmi::bridge::CreateOptions(), &region_)
                        .ok());
        webhmi::rt_sim::Config sim_config;
        sim_config.period_us = 1000;
        simulator_           = std::make_unique<webhmi::rt_sim::RtSimulator>(&region_, sim_config);
        thread_              = std::thread([this] { simulator_->run(stop_, 0); });
    }
    ~LiveRt() {
        stop_.store(true);
        thread_.join();
    }
    LiveRt(const LiveRt&)            = delete;
    LiveRt& operator=(const LiveRt&) = delete;

private:
    webhmi::bridge::SharedRegion region_;
    std::unique_ptr<webhmi::rt_sim::RtSimulator> simulator_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// The status of the daemon once `field` of it reaches `value`, or the last one that was seen.
json status_when(std::uint16_t port, const std::string& cookie, const char* field, int value) {
    json status;
    for (int i = 0; i < 200; ++i) {
        status = json::parse(http_exchange(port, "GET", "/api/v1/status", cookie).body);
        if (status.contains("status") && status["status"].is_object() &&
            status["status"].value(field, -1) == value) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return status;
}

// Waits for a status that the daemon sees as current.
bool wait_for_rt(std::uint16_t port, const std::string& cookie) {
    for (int i = 0; i < 200; ++i) {
        const json s = json::parse(http_exchange(port, "GET", "/api/v1/status", cookie).body);
        if (s["rt"]["state"] == "ok") {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

// What the record says of the five requests to the command endpoint and the three commands that
// got to the route (see the test).
void expect_command_record(const std::vector<json>& lines) {
    std::vector<json> commands;
    std::vector<json> posts;
    for (const json& line : lines) {
        if (line.at("type") == "command") {
            commands.push_back(line);
        } else if (line.at("path") == "/api/v1/commands") {
            posts.push_back(line);
        }
    }
    // The three that reached the route: no RT side, queued, refused by the contract.
    ASSERT_EQ(commands.size(), 3U);
    EXPECT_EQ(commands[0].at("result"), "rt_unavailable");
    EXPECT_EQ(commands[1].at("result"), "queued");
    EXPECT_EQ(commands[1].at("user"), "ana");
    EXPECT_EQ(commands[1].at("cmd"), "set_mode");
    EXPECT_EQ(commands[1].at("arg"), 2);
    EXPECT_EQ(commands[1].at("id"), 1);
    EXPECT_EQ(commands[1].at("addr"), "127.0.0.1");
    EXPECT_EQ(commands[2].at("result"), "invalid");
    // And the requests, with the ones that never got there.
    ASSERT_EQ(posts.size(), 5U);
    EXPECT_EQ(posts[0].at("status"), 401);
    EXPECT_EQ(posts[0].at("user"), "");
    EXPECT_EQ(posts[1].at("status"), 403);
    EXPECT_EQ(posts[1].at("user"), "bob") << "the refusal of a role says whose it was";
    EXPECT_EQ(posts[3].at("status"), 202);
    EXPECT_EQ(posts[3].at("user"), "ana");
}

}  // namespace

TEST(Daemon, AnOperatorCommandReachesTheRtSideAndIsInTheRecordAndAViewerOrNobodyIsRefused) {
    const TempTree tree;
    config::Config options        = local_config();
    options.auth.mode             = "password";
    options.auth.credentials_file = write_credentials(tree);
    options.audit.path            = (tree.site() / "audit.log").string();
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    const std::uint16_t port  = daemon.port();
    const std::string command = R"({"type":"set_mode","argument":2})";

    // Nobody: refused by the login, whatever there is on the other side.
    EXPECT_EQ(http_exchange(port, "POST", "/api/v1/commands", kJson, command).status, 401);

    const auto bob = http_exchange(port, "POST", "/api/v1/auth/login", kJson,
                                   login_body("bob", "bob-password-1"));
    ASSERT_EQ(bob.status, 200) << bob.raw;
    const std::string viewer = cookie_header(bob);
    // A viewer reads: refused by the role, and not a command that was refused by the contract.
    const auto forbidden = http_exchange(port, "POST", "/api/v1/commands", viewer + kJson, command);
    EXPECT_EQ(forbidden.status, 403) << forbidden.raw;

    const auto ana = http_exchange(port, "POST", "/api/v1/auth/login", kJson,
                                   login_body("ana", "ana-password-1"));
    ASSERT_EQ(ana.status, 200) << ana.raw;
    const std::string operator_cookie = cookie_header(ana);

    // An operator, and no RT side yet: nothing is queued for a process that is not there.
    const auto none =
        http_exchange(port, "POST", "/api/v1/commands", operator_cookie + kJson, command);
    EXPECT_EQ(none.status, 503) << none.raw;
    EXPECT_EQ(json::parse(none.body).at("error").at("code"), "rt_unavailable");

    {
        const LiveRt rt(options.bridge.region);
        EXPECT_TRUE(wait_for_rt(port, operator_cookie)) << "the daemon never saw a current status";

        const auto sent =
            http_exchange(port, "POST", "/api/v1/commands", operator_cookie + kJson, command);
        ASSERT_EQ(sent.status, 202) << sent.raw;
        EXPECT_EQ(json::parse(sent.body).at("id"), 1);
        const json after = status_when(port, operator_cookie, "mode", 2);
        EXPECT_EQ(after["status"]["mode"], 2) << after.dump();
        EXPECT_GE(after["status"]["commands_applied"].get<int>(), 1) << after.dump();

        // What the contract does not accept is refused here, with the reason.
        const auto bad = http_exchange(port, "POST", "/api/v1/commands", operator_cookie + kJson,
                                       R"({"type":"set_mode","argument":99})");
        EXPECT_EQ(bad.status, 400) << bad.raw;
    }
    daemon.stop();

    expect_command_record(audit_lines(tree.site() / "audit.log"));
}

TEST(Daemon, WithoutAuthenticationTheCommandEndpointIsOpenToTheLoopbackOnly) {
    // auth.mode none is only allowed on a loopback address (the existing rule); here the point is
    // that the command route is registered and works the same in that mode.
    const config::Config options = local_config();
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    const LiveRt rt(options.bridge.region);
    for (int i = 0; i < 200; ++i) {
        const json s = json::parse(http_exchange(daemon.port(), "GET", "/api/v1/status").body);
        if (s["rt"]["state"] == "ok") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto sent = http_exchange(daemon.port(), "POST", "/api/v1/commands", kJson,
                                    R"({"type":"reset_counters"})");
    EXPECT_EQ(sent.status, 202) << sent.raw;
    // A body that is not JSON is the guard's 415 and does not get to the route.
    EXPECT_EQ(http_exchange(daemon.port(), "POST", "/api/v1/commands",
                            "Content-Type: text/plain\r\n", R"({"type":"nop"})")
                  .status,
              415);
}

TEST(Daemon, WithAllEveryRequestIsInTheRecordAndTheRefusalsOfTheGuardToo) {
    const TempTree tree;
    config::Config options = audited_config(tree);
    options.audit.requests = config::AuditRequests::kAll;
    Daemon daemon(quick_passwords());
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    EXPECT_EQ(raw(daemon.port(), "GET /api/v1/health", "Host: localhost\r\n").status, 200);
    EXPECT_EQ(raw(daemon.port(), "GET /api/v1/health", "Host: rebind.example\r\n").status, 403);
    daemon.stop();

    const auto lines = audit_lines(tree.site() / "audit.log");
    ASSERT_EQ(lines.size(), 2U);
    EXPECT_EQ(lines[0].at("status"), 200);
    EXPECT_EQ(lines[1].at("status"), 403) << "the audit step is outside the guard";
}

TEST(Daemon, BehindAProxyTheRecordHasTheClientAndNotTheProxy) {
    const TempTree tree;
    config::Config options             = audited_config(tree);
    options.server.trust_forwarded_for = true;
    options.audit.requests             = config::AuditRequests::kAll;
    Daemon daemon(quick_passwords());
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    EXPECT_EQ(raw(daemon.port(), "GET /api/v1/health",
                  "Host: localhost\r\nX-Forwarded-For: 198.51.100.9\r\n")
                  .status,
              200);
    daemon.stop();
    const auto lines = audit_lines(tree.site() / "audit.log");
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0].at("addr"), "198.51.100.9");
}

TEST(Daemon, WithoutAPathNoRecordIsKept) {
    const TempTree tree;
    const config::Config options = local_config();
    ASSERT_TRUE(options.audit.path.empty());
    Daemon daemon;
    std::string error;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200);
    daemon.stop();
    EXPECT_EQ(daemon.audit_counters().queued, 0U);
}

TEST(Daemon, ARecordThatCannotBeKeptStopsTheStartAndTheNextStartAppends) {
    const TempTree tree;
    config::Config options = audited_config(tree);
    options.audit.path     = (tree.site() / "no-such-dir" / "audit.log").string();
    Daemon daemon(quick_passwords());
    std::string error;
    EXPECT_FALSE(daemon.start(options, &error));
    EXPECT_NE(error.find("no-such-dir"), std::string::npos) << error;
    EXPECT_FALSE(daemon.running());

    options.audit.path     = (tree.site() / "audit.log").string();
    options.audit.requests = config::AuditRequests::kAll;
    ASSERT_TRUE(daemon.start(options, &error)) << error;
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200)
        << "mode password lets the health check through";
    daemon.stop();
    ASSERT_TRUE(daemon.start(options, &error)) << error;  // started again: the file is appended to
    EXPECT_EQ(http_exchange(daemon.port(), "GET", "/api/v1/health").status, 200);
    daemon.stop();
    EXPECT_EQ(audit_lines(tree.site() / "audit.log").size(), 2U);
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
