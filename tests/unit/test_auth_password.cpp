// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/auth_password.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include "webhmi/api/auth_routes.h"
#include "webhmi/api/fake_bridge.h"
#include "webhmi/api/routes.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"
#include "webhmi/security/credentials.h"
#include "webhmi/security/login.h"
#include "webhmi/security/password.h"
#include "webhmi/security/role.h"
#include "webhmi/security/session.h"

namespace webhmi {
namespace {

using http::Method;
using http::Request;
using http::Response;
using nlohmann::json;
using security::Role;

// A header that has to be there, as text.
std::string header_of(const Response& r, const char* name) {
    const auto value = r.header(name);
    EXPECT_TRUE(value.has_value()) << name << " is not in the answer";
    return value ? std::string(*value) : std::string();
}

std::string fake_hash() {
    return "pbkdf2-sha256$100000$" + std::string(22, 'A') + "$" + std::string(43, 'A');
}

// What the daemon builds in mode `password`, with a verifier that knows two passwords.
class PasswordChain : public ::testing::Test {
protected:
    void SetUp() override {
        security::Credentials users;
        std::string why;
        ASSERT_TRUE(security::Credentials::parse(
            "ana:" + fake_hash() + ":operator\nbob:" + fake_hash() + ":viewer\n", &users, &why))
            << why;
        security::SessionConfig sc;
        sc.max_sessions = 8;
        sessions_       = std::make_unique<security::SessionStore>(sc);
        throttle_       = std::make_unique<security::LoginThrottle>();
        login_          = std::make_unique<security::LoginService>(
            std::move(users), sessions_.get(), throttle_.get(),
            [this](std::string_view password, const security::PasswordHash&) {
                if (hold_ != nullptr) {
                    hold_();
                }
                return password == "ana-password" || password == "bob-password";
            });
        authenticator_ = std::make_unique<http::PasswordAuthenticator>(sessions_.get());

        ASSERT_TRUE(api::register_routes(&router_, &bridge_, api::ApiConfig()));
        api::AuthRoutesConfig rc;
        rc.cookie_secure = secure_;
        ASSERT_TRUE(api::register_auth_routes(&router_, login_.get(), sessions_.get(), rc));
        // What the daemon registers and the commands will be.
        ASSERT_TRUE(router_.add(Method::kGet, "/api/v1/telemetry",
                                [](const Request&) { return Response::json(200, "{}"); }));
        ASSERT_TRUE(router_.add(Method::kPost, "/api/v1/commands",
                                [](const Request&) { return Response::json(202, "{}"); }));
        chain_.use(http::authenticate(authenticator_.get()));
        handler_ = chain_.wrap([this](const Request& r) { return router_.dispatch(r); });
    }

    Response send(Method method, const std::string& path, const std::string& cookie = "",
                  const std::string& body = "", const std::string& from = "10.0.0.1") const {
        Request r;
        r.method         = method;
        r.path           = path;
        r.body           = body;
        r.remote_address = from;
        if (!cookie.empty()) {
            r.headers.emplace_back("Cookie", cookie);
        }
        return handler_(r);
    }

    // Logs in; returns the Cookie header to send afterwards ("" if it failed).
    std::string log_in(const std::string& user, const std::string& password) const {
        const Response r = send(Method::kPost, "/api/v1/auth/login", "",
                                json{{"user", user}, {"password", password}}.dump());
        if (r.status != 200) {
            return "";
        }
        const std::string set = header_of(r, "Set-Cookie");
        return set.substr(0, set.find(';'));
    }

    bool secure_ = true;
    std::function<void()> hold_;
    api::FakeBridge bridge_;
    http::Router router_;
    std::unique_ptr<security::SessionStore> sessions_;
    std::unique_ptr<security::LoginThrottle> throttle_;
    std::unique_ptr<security::LoginService> login_;
    std::unique_ptr<http::PasswordAuthenticator> authenticator_;
    http::MiddlewareChain chain_;
    http::Handler handler_;
};

TEST(AccessFor, WhoNeedsWhat) {
    const auto a = [](Method m, const char* path) { return http::access_for(m, path); };
    // The page is public, the login and the liveness probe too.
    for (const char* path :
         {"/", "/index.html", "/assets/app.js", "/nothing", "/apiary.html", "/x/api/v1/status"}) {
        EXPECT_TRUE(a(Method::kGet, path).open) << path;
    }
    EXPECT_TRUE(a(Method::kPost, "/api/v1/auth/login").open);
    EXPECT_TRUE(a(Method::kGet, "/api/v1/health").open);
    EXPECT_TRUE(a(Method::kHead, "/api/v1/health").open);
    // Everything else under /api needs a session.
    EXPECT_FALSE(a(Method::kGet, "/api/v1/auth/login").open) << "login is a POST";
    EXPECT_FALSE(a(Method::kPost, "/api/v1/health").open);
    EXPECT_FALSE(a(Method::kGet, "/api/v1/status").open);
    EXPECT_FALSE(a(Method::kGet, "/api/v1/version").open);
    EXPECT_FALSE(a(Method::kGet, "/api/v1/telemetry").open);
    EXPECT_FALSE(a(Method::kGet, "/api").open);
    EXPECT_FALSE(a(Method::kGet, "/api/").open);
    EXPECT_FALSE(a(Method::kGet, "/api/v1/nothing").open) << "a path nobody listed";
    EXPECT_EQ(a(Method::kGet, "/api/v1/status").need, Role::kViewer);
    EXPECT_EQ(a(Method::kHead, "/api/v1/status").need, Role::kViewer);
    EXPECT_EQ(a(Method::kPost, "/api/v1/auth/logout").need, Role::kViewer);
    EXPECT_EQ(a(Method::kPost, "/api/v1/commands").need, Role::kOperator);
    EXPECT_EQ(a(Method::kPut, "/api/v1/status").need, Role::kOperator);
    EXPECT_EQ(a(Method::kDelete, "/api/v1/nothing").need, Role::kOperator);
    EXPECT_EQ(a(Method::kOptions, "/api/v1/status").need, Role::kOperator) << "fails closed";
}

TEST(AccessFor, ASpellingThatTheRouterMightReadAsApiIsApi) {
    for (const char* path : {"/API/v1/status", "/Api/v1/status", "/%61pi/v1/status",
                             "/%41PI/v1/status", "/api/v1/%73tatus", "/api/%zz", "/api/%00"}) {
        EXPECT_FALSE(http::access_for(Method::kGet, path).open) << path;
    }
}

TEST_F(PasswordChain, EverythingUnderApiNeedsASessionExceptTheLoginAndTheProbe) {
    for (const auto& [method, pattern] : router_.routes()) {
        const bool open = (method == Method::kPost && pattern == "/api/v1/auth/login") ||
                          (method == Method::kGet && pattern == "/api/v1/health");
        const Response r = send(method, pattern);
        if (open) {
            EXPECT_NE(r.status, 401) << http::to_string(method) << " " << pattern;
        } else {
            EXPECT_EQ(r.status, 401) << http::to_string(method) << " " << pattern;
        }
    }
}

TEST_F(PasswordChain, EveryPathOfTheApiDocumentNeedsASessionExceptTheOpenOnes) {
    const std::ifstream in(std::string(WEBHMI_SOURCE_DIR) + "/docs/api/openapi.json");
    ASSERT_TRUE(in.good());
    std::stringstream text;
    text << in.rdbuf();
    const json doc = json::parse(text.str());
    int seen       = 0;
    for (const auto& [path, item] : doc["paths"].items()) {
        for (const auto& [verb, op] : item.items()) {
            (void)op;
            Method method = Method::kGet;
            std::string upper(verb);
            for (char& c : upper) {
                c = static_cast<char>(c - 'a' + 'A');
            }
            ASSERT_TRUE(http::parse_method(upper, &method)) << verb;
            const bool open = (method == Method::kPost && path == "/api/v1/auth/login") ||
                              (method == Method::kGet && path == "/api/v1/health");
            const Response r = send(method, path);
            EXPECT_EQ(r.status == 401, !open) << upper << " " << path << " -> " << r.status;
            ++seen;
        }
    }
    EXPECT_GE(seen, 3);
}

TEST_F(PasswordChain, ThePageItselfIsPublic) {
    EXPECT_NE(send(Method::kGet, "/").status, 401);
    EXPECT_NE(send(Method::kGet, "/assets/app.js").status, 401);
}

TEST_F(PasswordChain, LoginGivesACookieAndTheCookieOpensTheApi) {
    const Response login = send(Method::kPost, "/api/v1/auth/login", "",
                                R"({"user":"ana","password":"ana-password"})");
    ASSERT_EQ(login.status, 200) << login.body;
    const json body = json::parse(login.body);
    EXPECT_EQ(body["user"], "ana");
    EXPECT_EQ(body["role"], "operator");
    EXPECT_EQ(body["auth"], "password");
    EXPECT_EQ(body["idle_timeout_s"], 900);
    EXPECT_EQ(login.body.find("ana-password"), std::string::npos)
        << "nothing of the password comes back";
    const std::string set = header_of(login, "Set-Cookie");
    EXPECT_EQ(set.rfind("webhmi_session=", 0), 0U);
    EXPECT_NE(set.find("HttpOnly"), std::string::npos);
    EXPECT_NE(set.find("SameSite=Strict"), std::string::npos);
    EXPECT_NE(set.find("Secure"), std::string::npos);
    EXPECT_NE(header_of(login, "Cache-Control").find("no-store"), std::string::npos);
    EXPECT_EQ(body.dump().find(set.substr(15, 43)), std::string::npos)
        << "the token is not in the body";

    const std::string cookie = set.substr(0, set.find(';'));
    EXPECT_EQ(send(Method::kGet, "/api/v1/status", cookie).status, 200);
    EXPECT_EQ(send(Method::kGet, "/api/v1/version", cookie).status, 200);
    EXPECT_EQ(send(Method::kGet, "/api/v1/status", "webhmi_session=" + std::string(43, 'A')).status,
              401);
    EXPECT_EQ(send(Method::kGet, "/api/v1/status", "other=" + cookie.substr(15)).status, 401);
}

class PlainHttpChain : public PasswordChain {
public:
    PlainHttpChain() { secure_ = false; }
};

TEST_F(PlainHttpChain, TheCookieHasNoSecureWhenTheConfigurationSaysSo) {
    const Response login = send(Method::kPost, "/api/v1/auth/login", "",
                                R"({"user":"ana","password":"ana-password"})");
    ASSERT_EQ(login.status, 200);
    const std::string set = header_of(login, "Set-Cookie");
    EXPECT_EQ(set.find("Secure"), std::string::npos) << set;
    EXPECT_NE(set.find("HttpOnly"), std::string::npos);
    EXPECT_EQ(header_of(send(Method::kPost, "/api/v1/auth/logout", set.substr(0, set.find(';'))),
                        "Set-Cookie")
                  .find("Secure"),
              std::string::npos);
}

TEST_F(PasswordChain, LogoutEndsTheSessionAndClearsTheCookie) {
    const std::string cookie = log_in("ana", "ana-password");
    ASSERT_FALSE(cookie.empty());
    const Response out = send(Method::kPost, "/api/v1/auth/logout", cookie);
    EXPECT_EQ(out.status, 200);
    EXPECT_EQ(header_of(out, "Set-Cookie").rfind("webhmi_session=; Max-Age=0", 0), 0U);
    EXPECT_EQ(send(Method::kGet, "/api/v1/status", cookie).status, 401)
        << "the token is dead on the server";
    EXPECT_EQ(sessions_->size(), 0U);
}

TEST_F(PasswordChain, WhoAmIAnswersWithTheSessionOrWith401) {
    EXPECT_EQ(send(Method::kGet, "/api/v1/auth/session").status, 401);
    const std::string cookie = log_in("bob", "bob-password");
    const Response r         = send(Method::kGet, "/api/v1/auth/session", cookie);
    ASSERT_EQ(r.status, 200);
    EXPECT_EQ(json::parse(r.body)["user"], "bob");
    EXPECT_EQ(json::parse(r.body)["role"], "viewer");
}

TEST_F(PasswordChain, AViewerReadsAndIsRefusedWhatChangesSomething) {
    const std::string viewer    = log_in("bob", "bob-password");
    const std::string operator_ = log_in("ana", "ana-password");
    EXPECT_EQ(send(Method::kGet, "/api/v1/telemetry", viewer).status, 200);
    EXPECT_EQ(send(Method::kPost, "/api/v1/commands", viewer, "{}").status, 403);
    EXPECT_EQ(send(Method::kPost, "/api/v1/commands", operator_, "{}").status, 202);
    EXPECT_EQ(send(Method::kPost, "/api/v1/commands", "", "{}").status, 401) << "no session at all";
}

TEST_F(PasswordChain, AViewerThatIsRefusedIsNamedForTheRecordButNotInTheAnswer) {
    const std::string cookie = log_in("bob", "bob-password");  // "webhmi_session=<token>"
    ASSERT_FALSE(cookie.empty());
    Request request;
    request.method = Method::kPost;
    request.path   = "/api/v1/commands";
    request.headers.emplace_back("Cookie", cookie);
    const http::AuthResult result = authenticator_->check(request);
    EXPECT_EQ(result.outcome, http::AuthResult::Outcome::kForbidden);
    EXPECT_EQ(result.identity.user, "bob");
    EXPECT_EQ(result.identity.role, Role::kViewer);
    EXPECT_NE(result.identity.session, 0U);
}

TEST_F(PasswordChain, ABadLoginIs401WithoutSayingWhichPartWasWrong) {
    const Response wrong =
        send(Method::kPost, "/api/v1/auth/login", "", R"({"user":"ana","password":"nope"})");
    const Response unknown =
        send(Method::kPost, "/api/v1/auth/login", "", R"({"user":"zed","password":"nope"})");
    EXPECT_EQ(wrong.status, 401);
    EXPECT_EQ(wrong.body, unknown.body) << "the same words";
    EXPECT_EQ(json::parse(wrong.body)["error"]["code"], "invalid_credentials");
    EXPECT_FALSE(wrong.header("Set-Cookie"));
}

TEST_F(PasswordChain, AMalformedLoginIs400AndABigOneIs413) {
    for (const char* body : {"", "{", "[]", "null", R"({"user":"ana"})", R"({"password":"x"})",
                             R"({"user":1,"password":"x"})", R"({"user":"ana","password":2})",
                             R"({"user":"ana","password":"x","extra":1})"}) {
        EXPECT_EQ(send(Method::kPost, "/api/v1/auth/login", "", body).status, 400) << body;
    }
    EXPECT_EQ(send(Method::kPost, "/api/v1/auth/login", "",
                   R"({"user":"ana","password":")" + std::string(2000, 'x') + R"("})")
                  .status,
              413);
}

TEST_F(PasswordChain, FiveFailuresFromOneClientAre429WithRetryAfterAndNoMoreWork) {
    int checks = 0;
    hold_      = [&checks] { ++checks; };
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(send(Method::kPost, "/api/v1/auth/login", "", R"({"user":"ana","password":"x"})")
                      .status,
                  401);
    }
    EXPECT_EQ(checks, 5);
    const Response r = send(Method::kPost, "/api/v1/auth/login", "",
                            R"({"user":"ana","password":"ana-password"})");
    EXPECT_EQ(r.status, 429);
    EXPECT_EQ(header_of(r, "Retry-After"), "1");
    EXPECT_EQ(checks, 5) << "the sixth cost nothing";
    EXPECT_EQ(send(Method::kPost, "/api/v1/auth/login", "",
                   R"({"user":"ana","password":"ana-password"})", "10.0.0.9")
                  .status,
              200)
        << "another client";
}

TEST_F(PasswordChain, AnotherLoginWhileOneIsBeingCheckedIs503WithRetryAfter) {
    std::promise<void> inside;
    std::promise<void> release;
    std::shared_future<void> may_finish = release.get_future().share();
    bool first                          = true;
    hold_                               = [&] {
        if (first) {
            first = false;
            inside.set_value();
            may_finish.wait();
        }
    };
    std::thread slow([&] { EXPECT_EQ(log_in("ana", "ana-password").empty(), false); });
    inside.get_future().wait();
    const Response r = send(Method::kPost, "/api/v1/auth/login", "",
                            R"({"user":"bob","password":"bob-password"})", "10.0.0.2");
    EXPECT_EQ(r.status, 503);
    EXPECT_EQ(header_of(r, "Retry-After"), "1");
    release.set_value();
    slow.join();
}

TEST_F(PasswordChain, AClientCannotGiveItselfAnIdentity) {
    Request r;
    r.method                 = Method::kGet;
    r.path                   = "/api/v1/status";
    r.identity.authenticated = true;
    r.identity.role          = Role::kOperator;
    r.identity.user          = "root";
    r.identity.session       = 7;
    EXPECT_EQ(handler_(r).status, 401) << "whatever the request says, the step decides";
}

// ---- mode none

TEST(NoAuth, EveryRequestIsAnonymousWithTheRoleOfTheConfiguration) {
    api::FakeBridge bridge;
    http::Router router;
    ASSERT_TRUE(api::register_routes(&router, &bridge, api::ApiConfig()));
    ASSERT_TRUE(api::register_auth_routes(&router, nullptr, nullptr, api::AuthRoutesConfig()));
    for (const Role role : {Role::kViewer, Role::kOperator}) {
        std::string error;
        auto authenticator = http::make_authenticator("none", role, &error);
        ASSERT_NE(authenticator, nullptr) << error;
        http::MiddlewareChain chain;
        chain.use(http::authenticate(authenticator.get()));
        const http::Handler handler =
            chain.wrap([&](const Request& r) { return router.dispatch(r); });
        Request r;
        r.path                = "/api/v1/auth/session";
        const Response answer = handler(r);
        ASSERT_EQ(answer.status, 200);
        const json body = json::parse(answer.body);
        EXPECT_EQ(body["auth"], "none");
        EXPECT_EQ(body["role"], security::to_string(role));
        EXPECT_EQ(body["user"], "");
        r.path = "/api/v1/status";
        EXPECT_EQ(handler(r).status, 200);
        r.method = Method::kPost;
        r.path   = "/api/v1/auth/login";
        EXPECT_EQ(handler(r).status, 404) << "there is no login in this mode";
    }
}

}  // namespace
}  // namespace webhmi
