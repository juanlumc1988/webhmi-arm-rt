// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The router with routes that have parameters, on whatever path and method bytes make: a path
// that is not a path is 400, one that has no route is 404, a wrong method is 405, and a
// parameter that reaches a handler is a whole non-empty segment.

#include <cstddef>
#include <cstdint>
#include <string>

#include "fuzz_input.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace {

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)

Response ok(const Request& /*request*/) {
    Response r;
    r.status = 200;
    return r;
}

Response with_id(const Request& request) {
    const auto it = request.params.find("id");
    FUZZ_CHECK(it != request.params.end());
    FUZZ_CHECK(!it->second.empty());
    return ok(request);
}

const Router& router() {
    static const Router built = [] {
        Router r;
        FUZZ_CHECK(r.add(Method::kGet, "/api/v1/status", ok));
        FUZZ_CHECK(r.add(Method::kGet, "/api/v1/items/{id}", with_id));
        FUZZ_CHECK(r.add(Method::kPost, "/api/v1/items/{id}/act", with_id));
        FUZZ_CHECK(r.add(Method::kGet, "/api/v1/items/latest", ok));
        return r;
    }();
    return built;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const Method kMethods[] = {Method::kGet, Method::kHead,   Method::kPost,
                                      Method::kPut, Method::kDelete, Method::kOptions};
    webhmi::fuzz::Input in(data, size);
    Request request;
    request.method   = kMethods[in.byte() % (sizeof(kMethods) / sizeof(kMethods[0]))];
    request.path     = in.rest();
    const Response r = router().dispatch(request);
    FUZZ_CHECK(r.status == 200 || r.status == 400 || r.status == 404 || r.status == 405);
    if (r.status == 405) {
        FUZZ_CHECK(r.header("Allow").has_value());
    }
    return 0;
}
