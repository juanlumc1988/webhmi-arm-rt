// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/api/routes.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <string>
#include <utility>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/core/version.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace api {

namespace {

using nlohmann::json;

// Responses are JSON that is never to be served from a cache: a status that is a
// minute old and looks current is worse than none.
http::Response json_response(const json& body) {
    http::Response r = http::Response::json(200, body.dump());
    r.set_header("Cache-Control", "no-store");
    return r;
}

// The status is stamped by the RT side on the bridge's clock, and `read_at_ns` is the same clock on
// this side. A stamp ahead of the reading (a clock that is not the same one, or a race of
// nanoseconds) is age 0, not a huge unsigned difference.
std::uint64_t status_age_ns(const BridgeSnapshot& s) {
    return (s.has_status && s.read_at_ns > s.status.timestamp_ns)
               ? s.read_at_ns - s.status.timestamp_ns
               : 0;
}

const char* state_name(const BridgeSnapshot& s, std::uint64_t age_ns,
                       std::uint64_t stale_after_ns) {
    if (!s.connected) {
        return "disconnected";
    }
    if (!s.has_status) {
        return "waiting";
    }
    return age_ns > stale_after_ns ? "stale" : "ok";
}

json status_body(const BridgeSnapshot& s, std::uint64_t stale_after_ns) {
    const std::uint64_t age_ns = status_age_ns(s);
    json rt;
    rt["state"]  = state_name(s, age_ns, stale_after_ns);
    rt["age_ms"] = s.has_status ? json(static_cast<double>(age_ns) / 1e6) : json(nullptr);

    json status = nullptr;
    if (s.has_status) {
        status["cycle_count"]       = s.status.cycle_count;
        status["mode"]              = s.status.mode;
        status["flags"]             = s.status.flags;
        status["worst_lateness_ns"] = s.status.worst_lateness_ns;
        status["commands_applied"]  = s.status.commands_applied;
        status["commands_rejected"] = s.status.commands_rejected;
    }

    json telemetry = nullptr;
    if (s.connected) {
        telemetry["queued"]     = s.telemetry.queued;
        telemetry["dropped"]    = s.telemetry.dropped;
        telemetry["high_water"] = s.telemetry.high_water;
        telemetry["capacity"]   = s.telemetry.capacity;
    }

    json body;
    body["rt"]        = std::move(rt);
    body["status"]    = std::move(status);
    body["telemetry"] = std::move(telemetry);
    return body;
}

}  // namespace

bool rt_is_current(const BridgeSnapshot& snapshot, std::uint64_t stale_after_ms) {
    return snapshot.connected && snapshot.has_status &&
           status_age_ns(snapshot) <= stale_after_ms * 1000000ULL;
}

bool register_routes(http::Router* router, IBridgeReader* reader, const ApiConfig& config) {
    const std::uint64_t stale_after_ns = config.stale_after_ms * 1000000ULL;
    bool ok                            = true;

    ok = router->add(http::Method::kGet, "/api/v1/health", [](const http::Request&) {
        json body;
        body["status"] = "ok";
        return json_response(body);
    }) && ok;

    ok = router->add(http::Method::kGet, "/api/v1/version", [](const http::Request&) {
        json bridge_version;
        bridge_version["major"] = bridge::kVersionMajor;
        bridge_version["minor"] = bridge::kVersionMinor;
        json body;
        body["version"] = webhmi::version();
        body["api"]     = "v1";
        body["bridge"]  = std::move(bridge_version);
        return json_response(body);
    }) && ok;

    ok = router->add(http::Method::kGet, "/api/v1/status",
                     [reader, stale_after_ns](const http::Request&) {
                         return json_response(status_body(reader->read(), stale_after_ns));
                     }) &&
         ok;
    return ok;
}

}  // namespace api
}  // namespace webhmi
