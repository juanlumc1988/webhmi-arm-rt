// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The minimal application of the server spike (E5.2): the same three routes behind whichever
// IHttpServer adapter is being measured, so that what differs between the measurements is the
// server library and nothing else. Not the real API: no bridge, no JSON library, no front end,
// so that the cost of those does not hide the cost of the server.

#ifndef WEBHMI_TOOLS_SERVER_BENCH_BENCH_APP_H
#define WEBHMI_TOOLS_SERVER_BENCH_BENCH_APP_H

#include "webhmi/http/server.h"

namespace webhmi {
namespace server_bench {

// GET /ping    "pong", the least a response can be.
// GET /status  a JSON object of about 400 bytes, the size of the real /api/v1/status.
// POST /echo   {"bytes":N}, N being the size of the body it was given.
http::Dispatcher make_dispatcher();

}  // namespace server_bench
}  // namespace webhmi

#endif  // WEBHMI_TOOLS_SERVER_BENCH_BENCH_APP_H
