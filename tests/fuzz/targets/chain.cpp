// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The whole chain with the router, in the order the daemon builds it, driven by bytes: a method,
// a path, a query, headers and a body, with or without the cookie of a live session (so that the
// requests that are let through are reached too, and not only the refusals). The properties are
// the ones the design depends on:
//
//   * every answer, whoever gave it, has the security headers;
//   * without a session nothing is served but the health check (and a login that is right): the
//     chain fails closed, whatever the path looks like once decoded, cased or doubled.

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "fixture.h"
#include "fuzz_input.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/forwarded.h"
#include "webhmi/http/guard.h"
#include "webhmi/http/limits.h"
#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/security_headers.h"
#include "webhmi/http/types.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace webhmi;  // NOLINT(google-build-using-namespace)
    static const http::Method kMethods[] = {
        http::Method::kGet,   http::Method::kHead,   http::Method::kPost,   http::Method::kPut,
        http::Method::kPatch, http::Method::kDelete, http::Method::kOptions};
    static const char* const kPeers[] = {"127.0.0.1", "10.0.0.1", "::1"};

    fuzz::Input in(data, size);
    fuzz::PasswordSite site;

    http::MiddlewareChain chain;
    chain.use(http::resolve_client_address());
    chain.use(http::add_security_headers());
    chain.use(http::limit_requests(http::LimitsConfig()));
    chain.use(http::guard_requests(http::GuardConfig()));
    chain.use(http::authenticate(site.authenticator.get()));
    const http::Handler handler =
        chain.wrap([&site](const http::Request& r) { return site.router.dispatch(r); });

    const std::uint8_t flags = in.byte();
    const bool with_session  = (flags & 1U) != 0;
    const bool with_host     = (flags & 2U) != 0;
    const bool with_json     = (flags & 4U) != 0;

    http::Request request;
    request.method         = kMethods[in.byte() % (sizeof(kMethods) / sizeof(kMethods[0]))];
    request.path           = in.str(300);
    request.remote_address = kPeers[in.byte() % 3];
    http::parse_query(in.str(60), &request.query);
    if (with_host) {
        request.headers.emplace_back("Host", "localhost:8080");
    }
    if (with_json) {
        request.headers.emplace_back("Content-Type", "application/json");
    }
    if (with_session) {
        request.headers.emplace_back("Cookie", site.valid_cookie());
    }
    for (std::uint8_t n = in.byte() % 6; n > 0; --n) {
        std::string name  = in.str(24);
        std::string value = in.str(100);
        request.headers.emplace_back(std::move(name), std::move(value));
    }
    request.body = in.rest();

    const bool had_cookie_of_the_session = with_session;
    const http::Response r               = handler(request);

    FUZZ_CHECK(r.status >= 200 && r.status <= 599);
    FUZZ_CHECK(r.header("Content-Security-Policy").has_value());
    FUZZ_CHECK(r.header("X-Content-Type-Options").has_value());

    // Fail closed: what was let through without a session is the health check and nothing else.
    // (A cookie of the headers the fuzzer wrote is not a session: the token is random each time.)
    if (!had_cookie_of_the_session && r.status >= 200 && r.status < 300) {
        const bool reads =
            request.method == http::Method::kGet || request.method == http::Method::kHead;
        // (And the login, which a body of the right two words does open: its own target holds it
        // to exactly that.)
        const bool is_login =
            request.method == http::Method::kPost && request.path == "/api/v1/auth/login";
        FUZZ_CHECK((reads && request.path == "/api/v1/health") || is_login);
    }
    return 0;
}
