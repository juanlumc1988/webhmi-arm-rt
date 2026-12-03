// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What a browser can be made to do (docs/adr/0008, section 4): the Host, the Origin and the
// Content-Type that a request may have, the headers that every response has, and whose request it
// is behind a proxy.

#include "webhmi/http/guard.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "webhmi/http/forwarded.h"
#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/security_headers.h"
#include "webhmi/http/types.h"

using webhmi::http::GuardConfig;
using webhmi::http::Handler;
using webhmi::http::Method;
using webhmi::http::MiddlewareChain;
using webhmi::http::Request;
using webhmi::http::Response;

namespace {

// A header that has to be there, as text.
std::string header_of(const Response& r, const char* name) {
    const auto value = r.header(name);
    EXPECT_TRUE(value.has_value()) << name << " is not in the answer";
    return value ? std::string(*value) : std::string();
}

Request make(Method method, std::vector<std::pair<std::string, std::string>> headers,
             const std::string& body = "") {
    Request r;
    r.method  = method;
    r.path    = "/api/v1/status";
    r.body    = body;
    r.headers = std::move(headers);
    return r;
}

// A request to localhost, which a test then changes.
Request from_localhost(Method method = Method::kGet) {
    return make(method, {{"Host", "localhost:8080"}});
}

class Guard : public ::testing::Test {
protected:
    void SetUp() override { configure(GuardConfig()); }

    void configure(const GuardConfig& config) {
        MiddlewareChain chain;
        chain.use(webhmi::http::guard_requests(config));
        handler_ = chain.wrap([this](const Request&) {
            ++reached_;
            return Response::json(200, "{}");
        });
        reached_ = 0;
    }

    // The status the guard answers, and whether the request got through.
    int status(const Request& r) {
        const int before = reached_;
        const Response a = handler_(r);
        passed_          = reached_ != before;
        return a.status;
    }
    std::string code(const Request& r) {
        const Response a = handler_(r);
        const auto doc   = nlohmann::json::parse(a.body, nullptr, false);
        return doc.is_discarded() || !doc.contains("error") ? "" : doc["error"]["code"];
    }

    Handler handler_;
    int reached_ = 0;
    bool passed_ = false;
};

Request with_header(Request r, const std::string& name, const std::string& value) {
    r.headers.emplace_back(name, value);
    return r;
}

}  // namespace

// ---- Host -------------------------------------------------------------------

TEST_F(Guard, ByDefaultTheNamesOfTheLoopbackAreServedWhateverThePort) {
    for (const char* host : {"localhost", "localhost:8080", "LOCALHOST:1", "127.0.0.1",
                             "127.0.0.1:65535", "[::1]", "[::1]:8080"}) {
        EXPECT_EQ(status(make(Method::kGet, {{"Host", host}})), 200) << host;
        EXPECT_TRUE(passed_) << host;
    }
}

TEST_F(Guard, AnyOtherHostIsRefusedBeforeAnythingElseLooksAtTheRequest) {
    for (const char* host : {"evil.example",
                             "localhost.evil.example",
                             "evil.example:8080",
                             "0.0.0.0",
                             "127.0.0.2",
                             "10.0.0.5",
                             "localhost@evil.example",
                             "localhost:abc",
                             "localhost:",
                             "localhost:99999",
                             "localhost:-1",
                             "[::1",
                             "::1",
                             "[::2]",
                             " localhost",
                             "localhost ",
                             "local host",
                             "local%68ost",
                             "localhost/",
                             "localhost.",
                             "",
                             "[::1]x",
                             "[::1]:",
                             "[evil]"}) {
        EXPECT_EQ(status(make(Method::kGet, {{"Host", host}})), 403) << "'" << host << "'";
        EXPECT_FALSE(passed_) << host;
        EXPECT_EQ(code(make(Method::kGet, {{"Host", host}})), "host_not_allowed") << host;
    }
    EXPECT_EQ(status(make(Method::kGet, {})), 403) << "no Host at all";
    EXPECT_EQ(status(make(Method::kGet, {{"Host", "localhost"}, {"Host", "localhost"}})), 403)
        << "two of them: which one a proxy and this server read could differ";
}

TEST_F(Guard, TheRefusalDoesNotRepeatWhatTheClientSent) {
    const Response a = handler_(make(Method::kGet, {{"Host", "attacker-chosen.example"}}));
    EXPECT_EQ(a.status, 403);
    EXPECT_EQ(a.body.find("attacker"), std::string::npos) << a.body;
}

TEST_F(Guard, ALongHostIsRefusedNotParsedForEver) {
    EXPECT_EQ(status(make(Method::kGet, {{"Host", std::string(100000, 'a')}})), 403);
}

TEST_F(Guard, TheListReplacesTheDefaultAndNamesAreComparedWithoutTheirCaseOrPort) {
    GuardConfig config;
    config.allowed_hosts = {"Hmi.Example", "10.0.0.5", "fe80::1"};
    configure(config);
    for (const char* host : {"hmi.example", "HMI.EXAMPLE:8443", "10.0.0.5:80", "[fe80::1]:9"}) {
        EXPECT_EQ(status(make(Method::kGet, {{"Host", host}})), 200) << host;
    }
    for (const char* host : {"localhost", "127.0.0.1", "[::1]", "hmi.example.evil", "10.0.0.6"}) {
        EXPECT_EQ(status(make(Method::kGet, {{"Host", host}})), 403) << host;
    }
}

TEST_F(Guard, EveryMethodAndPathNeedsAHost) {
    for (const Method m : {Method::kGet, Method::kHead, Method::kPost, Method::kPut,
                           Method::kDelete, Method::kPatch, Method::kOptions}) {
        EXPECT_EQ(status(make(m, {{"Host", "evil.example"}})), 403);
    }
}

// ---- Origin -----------------------------------------------------------------

TEST_F(Guard, ReadsAreNotCheckedForAnOrigin) {
    for (const char* origin : {"http://evil.example", "null", ""}) {
        EXPECT_EQ(status(with_header(from_localhost(Method::kGet), "Origin", origin)), 200)
            << origin;
        EXPECT_EQ(status(with_header(from_localhost(Method::kHead), "Origin", origin)), 200)
            << origin;
    }
}

TEST_F(Guard, AWebSocketUpgradeIsCheckedLikeAWrite) {
    for (const char* upgrade : {"websocket", "WebSocket", "h2c, websocket", "websocket , h2c"}) {
        const Request r = with_header(from_localhost(), "Upgrade", upgrade);
        EXPECT_EQ(status(with_header(r, "Origin", "http://evil.example")), 403) << upgrade;
        EXPECT_EQ(code(with_header(r, "Origin", "http://evil.example")), "origin_not_allowed");
        EXPECT_EQ(status(with_header(r, "Origin", "http://localhost:8080")), 200) << upgrade;
        EXPECT_EQ(status(r), 200) << "no Origin: not a browser";
    }
    // Not an upgrade to a WebSocket: a read like any other.
    const Request other = with_header(from_localhost(), "Upgrade", "websocketx");
    EXPECT_EQ(status(with_header(other, "Origin", "http://evil.example")), 200);
}

TEST_F(Guard, AWriteMustComeFromTheOriginItWasServedFromOrFromNoBrowserAtAll) {
    for (const Method m : {Method::kPost, Method::kPut, Method::kPatch, Method::kDelete}) {
        EXPECT_EQ(status(from_localhost(m)), 200) << "no Origin: a script, which has no cookie";
        EXPECT_EQ(status(with_header(from_localhost(m), "Origin", "http://localhost:8080")), 200);
        // The daemon does not know of the TLS in front of it: the scheme is not compared.
        EXPECT_EQ(status(with_header(from_localhost(m), "Origin", "https://localhost:8080")), 200);
        EXPECT_EQ(status(with_header(from_localhost(m), "Origin", "HTTP://LOCALHOST:8080")), 200);
        for (const char* bad :
             {"http://evil.example", "http://localhost", "http://localhost:8081",
              "http://localhost.evil.example:8080", "null", "", "localhost:8080",
              "ftp://localhost:8080", "http://localhost:8080/", "http://localhost:8080/x",
              "http://user@localhost:8080", "http://localhost:8080 ", "http://", "https://",
              "http://[::1]:8080"}) {
            EXPECT_EQ(status(with_header(from_localhost(m), "Origin", bad)), 403) << bad;
            EXPECT_FALSE(passed_) << bad;
            EXPECT_EQ(code(with_header(from_localhost(m), "Origin", bad)), "origin_not_allowed")
                << bad;
        }
        EXPECT_EQ(
            status(with_header(with_header(from_localhost(m), "Origin", "http://localhost:8080"),
                               "Origin", "http://localhost:8080")),
            403)
            << "two of them";
    }
}

TEST_F(Guard, TheOriginsOfTheListAreAllowedBesidesTheOneOfTheHost) {
    GuardConfig config;
    config.allowed_origins = {"https://hmi.example", "http://10.0.0.5:8080"};
    configure(config);
    for (const char* origin : {"https://hmi.example", "HTTPS://HMI.EXAMPLE", "http://10.0.0.5:8080",
                               "http://localhost:8080"}) {
        EXPECT_EQ(status(with_header(from_localhost(Method::kPost), "Origin", origin)), 200)
            << origin;
    }
    for (const char* origin : {"http://hmi.example", "https://hmi.example:8443",
                               "https://evil.hmi.example", "http://10.0.0.5", "null"}) {
        EXPECT_EQ(status(with_header(from_localhost(Method::kPost), "Origin", origin)), 403)
            << origin;
    }
}

TEST_F(Guard, TheOriginOfAnotherSiteWithTheSameNameAndPortAsTheHostIsTheHostsOwn) {
    // Behind a proxy that keeps Host, the origin of the page is the one the browser typed.
    GuardConfig config;
    config.allowed_hosts = {"hmi.example"};
    configure(config);
    const Request r =
        make(Method::kPost, {{"Host", "hmi.example"}, {"Origin", "https://hmi.example"}});
    EXPECT_EQ(status(r), 200);
    const Request other =
        make(Method::kPost, {{"Host", "hmi.example"}, {"Origin", "https://hmi.example:8443"}});
    EXPECT_EQ(status(other), 403);
}

// ---- Content-Type -----------------------------------------------------------

TEST_F(Guard, ABodyIsJsonOrItIsNot415) {
    const std::string body = R"({"a":1})";
    for (const char* ok : {"application/json", "Application/JSON",
                           "application/json; charset=utf-8", "application/json;charset=UTF-8",
                           "application/json ; charset=\"utf-8\"", " application/json "}) {
        Request r = with_header(from_localhost(Method::kPost), "Content-Type", ok);
        r.body    = body;
        EXPECT_EQ(status(r), 200) << ok;
    }
    for (const char* bad :
         {"text/plain", "application/x-www-form-urlencoded", "multipart/form-data; boundary=x",
          "application/jsonx", "application/json, text/plain", "application/json; charset=latin1",
          "application/json; boundary=x", "application/json; charset=utf-8; x=y", "json", "",
          "text/plain; application/json"}) {
        Request r = with_header(from_localhost(Method::kPost), "Content-Type", bad);
        r.body    = body;
        EXPECT_EQ(status(r), 415) << "'" << bad << "'";
        EXPECT_FALSE(passed_);
        EXPECT_EQ(code(r), "unsupported_media_type");
    }
    Request none = from_localhost(Method::kPost);
    none.body    = body;
    EXPECT_EQ(status(none), 415) << "a body that says nothing about what it is";

    Request twice =
        with_header(with_header(from_localhost(Method::kPost), "Content-Type", "application/json"),
                    "Content-Type", "text/plain");
    twice.body = body;
    EXPECT_EQ(status(twice), 415) << "two of them";
}

TEST_F(Guard, NoBodyNeedsNoType) {
    EXPECT_EQ(status(from_localhost(Method::kPost)), 200);
    EXPECT_EQ(status(from_localhost(Method::kGet)), 200);
    EXPECT_EQ(status(with_header(from_localhost(Method::kPost), "Content-Type", "text/plain")), 200)
        << "what a type says of nothing does not matter";
}

TEST_F(Guard, TheChecksComeInOrderHostThenOriginThenType) {
    Request r = make(Method::kPost, {{"Host", "evil.example"}, {"Origin", "http://other"}}, "x");
    EXPECT_EQ(code(r), "host_not_allowed");
    r = make(Method::kPost, {{"Host", "localhost"}, {"Origin", "http://other"}}, "x");
    EXPECT_EQ(code(r), "origin_not_allowed");
    r = make(Method::kPost, {{"Host", "localhost"}, {"Origin", "http://localhost"}}, "x");
    EXPECT_EQ(code(r), "unsupported_media_type");
}

TEST_F(Guard, NoAnswerHasAnyCorsHeader) {
    for (const Request& r :
         {from_localhost(), make(Method::kGet, {{"Host", "evil.example"}}),
          with_header(from_localhost(Method::kOptions), "Origin", "http://evil.example"),
          with_header(
              with_header(from_localhost(Method::kOptions), "Origin", "http://localhost:8080"),
              "Access-Control-Request-Method", "POST")}) {
        for (const auto& h : handler_(r).headers) {
            EXPECT_NE(h.first.rfind("Access-Control-", 0), 0U) << h.first;
        }
    }
}

// ---- the headers of every response -------------------------------------------

TEST(SecurityHeaders, EveryResponseHasThemWhateverItIs) {
    MiddlewareChain chain;
    chain.use(webhmi::http::add_security_headers());
    for (const int status : {200, 400, 401, 403, 404, 500, 503}) {
        const Handler h =
            chain.wrap([status](const Request&) { return Response::error(status, "x", "y"); });
        const Response r = h(Request());
        EXPECT_EQ(header_of(r, "Content-Security-Policy"), webhmi::http::kContentSecurityPolicy);
        EXPECT_EQ(header_of(r, "X-Content-Type-Options"), "nosniff");
        EXPECT_EQ(header_of(r, "Referrer-Policy"), "no-referrer");
        EXPECT_EQ(header_of(r, "X-Frame-Options"), "DENY");
        EXPECT_EQ(header_of(r, "Cross-Origin-Resource-Policy"), "same-origin");
        EXPECT_FALSE(r.header("Strict-Transport-Security")) << "the proxy's to say";
        EXPECT_EQ(r.status, status);
    }
}

TEST(SecurityHeaders, TheRefusalOfAnInnerStepHasThemToo) {
    MiddlewareChain chain;
    chain.use(webhmi::http::add_security_headers());
    chain.use(webhmi::http::guard_requests(GuardConfig()));
    const Handler h  = chain.wrap([](const Request&) { return Response::json(200, "{}"); });
    const Response r = h(make(Method::kGet, {{"Host", "evil.example"}}));
    EXPECT_EQ(r.status, 403);
    EXPECT_TRUE(r.header("Content-Security-Policy"));
    EXPECT_TRUE(r.header("X-Frame-Options"));
}

TEST(SecurityHeaders, OneThatTheResponseHasIsLeftAloneAndNeverRepeated) {
    MiddlewareChain chain;
    chain.use(webhmi::http::add_security_headers());
    const Handler h  = chain.wrap([](const Request&) {
        Response r = Response::json(200, "{}");
        r.set_header("X-Frame-Options", "SAMEORIGIN");
        r.set_header("x-content-type-options", "nosniff");
        return r;
    });
    const Response r = h(Request());
    EXPECT_EQ(header_of(r, "X-Frame-Options"), "SAMEORIGIN");
    int nosniff = 0;
    for (const auto& header : r.headers) {
        nosniff += webhmi::http::equals_ignore_case(header.first, "X-Content-Type-Options") ? 1 : 0;
    }
    EXPECT_EQ(nosniff, 1);
}

TEST(SecurityHeaders, ThePolicyAllowsNothingInlineNothingRemoteAndNoFraming) {
    const std::string csp = webhmi::http::kContentSecurityPolicy;
    for (const char* bad :
         {"unsafe-inline", "unsafe-eval", "*", "http:", "https:", "blob:", "data: "}) {
        EXPECT_EQ(csp.find(bad), std::string::npos) << bad;
    }
    for (const char* needed :
         {"default-src 'none'", "script-src 'self'", "style-src 'self'", "connect-src 'self'",
          "base-uri 'none'", "form-action 'self'", "frame-ancestors 'none'"}) {
        EXPECT_NE(csp.find(needed), std::string::npos) << needed;
    }
    // Images may be data: URIs (an icon inlined into the styles), and only those.
    EXPECT_NE(csp.find("img-src 'self' data:"), std::string::npos);
}

// ---- whose request it is ----------------------------------------------------

namespace {

Request via_proxy(const std::string& peer, std::vector<std::string> forwarded_for) {
    Request r;
    r.remote_address = peer;
    for (std::string& value : forwarded_for) {
        r.headers.emplace_back("X-Forwarded-For", std::move(value));
    }
    return r;
}

}  // namespace

TEST(Forwarded, TheClientIsTheLastEntryTheProxyAppended) {
    using webhmi::http::forwarded_client;
    EXPECT_EQ(forwarded_client(via_proxy("127.0.0.1", {"203.0.113.7"})), "203.0.113.7");
    // What the client wrote before the proxy is not believed: the first entry can be anything.
    EXPECT_EQ(forwarded_client(via_proxy("127.0.0.1", {"6.6.6.6, 203.0.113.7"})), "203.0.113.7");
    EXPECT_EQ(forwarded_client(via_proxy("127.0.0.1", {"6.6.6.6,7.7.7.7,203.0.113.7"})),
              "203.0.113.7");
    EXPECT_EQ(forwarded_client(via_proxy("127.0.0.1", {"6.6.6.6 ,\t203.0.113.7 \t"})),
              "203.0.113.7");
    EXPECT_EQ(forwarded_client(via_proxy("::1", {"2001:db8::7"})), "2001:db8::7");
    EXPECT_EQ(forwarded_client(via_proxy("::ffff:127.0.0.1", {"203.0.113.7"})), "203.0.113.7");
    EXPECT_EQ(forwarded_client(via_proxy("127.0.0.5", {"203.0.113.7"})), "203.0.113.7");
    // A proxy that adds a field of its own instead of extending the first.
    EXPECT_EQ(forwarded_client(via_proxy("127.0.0.1", {"6.6.6.6", "203.0.113.7"})), "203.0.113.7");
}

TEST(Forwarded, OnlyAConnectionFromTheLoopbackIsAProxyWeTrust) {
    using webhmi::http::forwarded_client;
    for (const char* peer :
         {"10.0.0.9", "203.0.113.7", "::2", "2001:db8::1", "", "localhost", "0.0.0.0"}) {
        EXPECT_FALSE(forwarded_client(via_proxy(peer, {"1.2.3.4"}))) << "'" << peer << "'";
    }
}

TEST(Forwarded, WhatIsNotAnAddressIsNotBelieved) {
    using webhmi::http::forwarded_client;
    for (const char* bad : {"", " ", ",", "1.2.3.4,", "1.2.3.4, unknown", "1.2.3.4:5678", "[::1]",
                            "1.2.3.4, 5.6.7.8:80", "evil.example", "1.2.3", "1.2.3.4 5.6.7.8",
                            "1.2.3.4;for=5.6.7.8", "for=1.2.3.4", "fe80::1%eth0", "-1.2.3.4"}) {
        EXPECT_FALSE(forwarded_client(via_proxy("127.0.0.1", {bad}))) << "'" << bad << "'";
    }
    EXPECT_FALSE(forwarded_client(via_proxy("127.0.0.1", {})));
    EXPECT_FALSE(forwarded_client(via_proxy("127.0.0.1", {std::string(5000, '1')})));
}

TEST(Forwarded, TheStepChangesWhatTheRestOfTheChainSeesAndNothingElse) {
    MiddlewareChain chain;
    chain.use(webhmi::http::resolve_client_address());
    std::string seen;
    std::size_t headers = 0;
    const Handler h     = chain.wrap([&](const Request& r) {
        seen    = r.remote_address;
        headers = r.headers.size();
        return Response::json(200, "{}");
    });
    Request r           = via_proxy("127.0.0.1", {"6.6.6.6, 203.0.113.7"});
    r.headers.emplace_back("Host", "localhost");
    h(r);
    EXPECT_EQ(seen, "203.0.113.7");
    EXPECT_EQ(headers, 2U);
    EXPECT_EQ(r.remote_address, "127.0.0.1") << "the request of the caller is not touched";

    h(via_proxy("127.0.0.1", {"unknown"}));
    EXPECT_EQ(seen, "127.0.0.1");
    h(via_proxy("10.0.0.9", {"203.0.113.7"}));
    EXPECT_EQ(seen, "10.0.0.9");
}
