// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The endpoints of the HTTP API, version 1. The shape of every response is
// described in docs/api/openapi.json, which is what the tests of E2.4 hold the
// real responses to.
//
//   GET /api/v1/health    this process is up and serving
//   GET /api/v1/version   what is running: the program, the API, the bridge
//   GET /api/v1/status    the real-time side's last status, and whether it is
//                         current
//
// /status answers 200 whatever the state of the RT side. "The real-time process
// is not there" is something the interface has to show, not an error of the
// request, so it is part of the body (`rt.state`) and not of the status line.

#ifndef WEBHMI_API_ROUTES_H
#define WEBHMI_API_ROUTES_H

#include <cstdint>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/http/router.h"

namespace webhmi {
namespace api {

struct ApiConfig {
    // A status older than this is reported as stale. Compared with the age of
    // the status on the bridge's clock, not with when the web side last looked.
    std::uint64_t stale_after_ms = 1000;
};

// Adds the endpoints to `router`. `reader` must outlive the router. Returns
// false if a route could not be added (one of them already is registered).
bool register_routes(http::Router* router, IBridgeReader* reader, const ApiConfig& config);

}  // namespace api
}  // namespace webhmi

#endif  // WEBHMI_API_ROUTES_H
