// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The body of a login, as the route reads it. Whatever the bytes are, the answer is one of the
// documented ones, and a session is made for exactly one body: a JSON object with the user and
// the password of the only user there is.

#include <cstddef>
#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include "fixture.h"
#include "fuzz_input.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace webhmi;  // NOLINT(google-build-using-namespace)
    fuzz::PasswordSite site;

    http::Request request;
    request.method         = http::Method::kPost;
    request.path           = "/api/v1/auth/login";
    request.remote_address = "10.0.0.1";
    request.headers.emplace_back("Content-Type", "application/json");
    request.body.assign(reinterpret_cast<const char*>(data), size);

    const http::Response r = site.router.dispatch(request);
    FUZZ_CHECK(r.status == 200 || r.status == 400 || r.status == 401 || r.status == 413);

    if (r.status == 200) {
        // The only way in: exactly this user with exactly this password.
        const nlohmann::json body = nlohmann::json::parse(request.body, nullptr, false);
        FUZZ_CHECK(body.is_object());
        FUZZ_CHECK(body.value("user", "") == "ana");
        FUZZ_CHECK(body.value("password", "") == "pw");
        FUZZ_CHECK(site.sessions->size() == 1);
        const auto cookie = r.header("Set-Cookie");
        FUZZ_CHECK(cookie.has_value());
        FUZZ_CHECK(cookie->find("HttpOnly") != std::string_view::npos);
    } else {
        FUZZ_CHECK(site.sessions->size() == 0);
        FUZZ_CHECK(!r.header("Set-Cookie").has_value());
    }
    return 0;
}
