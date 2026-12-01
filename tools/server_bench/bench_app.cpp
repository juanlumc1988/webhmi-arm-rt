// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "bench_app.h"

#include <memory>
#include <string>

#include "webhmi/http/router.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace server_bench {

namespace {

// The shape of what /api/v1/status answers when the real-time side is there.
const char* const kStatus =
    R"({"rt":{"state":"ok","age_ms":3},"status":{"cycle_count":123456789,"commands_applied":42,)"
    R"("telemetry_dropped":0,"commands_rejected":0,"last_cycle_ns":48211,"max_cycle_ns":91775,)"
    R"("mode":1,"flags":0,"uptime_ms":86400000},"telemetry":{"capacity":1024,"high_water":17,)"
    R"("dropped":0,"pushed":987654321},"commands":{"capacity":256,"queued":0,"rejected":0},)"
    R"("region":{"name":"/webhmi","bytes":173184,"version":"1.0"}})";

}  // namespace

http::Dispatcher make_dispatcher() {
    auto router = std::make_shared<http::Router>();
    router->add(http::Method::kGet, "/ping", [](const http::Request&) {
        http::Response response;
        response.set_header("Content-Type", "text/plain");
        response.body = "pong";
        return response;
    });
    router->add(http::Method::kGet, "/status",
                [](const http::Request&) { return http::Response::json(200, kStatus); });
    router->add(http::Method::kPost, "/echo", [](const http::Request& request) {
        return http::Response::json(200, "{\"bytes\":" + std::to_string(request.body.size()) + "}");
    });
    return [router](const http::Request& request) { return router->dispatch(request); };
}

}  // namespace server_bench
}  // namespace webhmi
