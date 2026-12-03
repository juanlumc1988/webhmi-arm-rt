// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What a browser can be made to do (docs/adr/0008, section 4): the step of the chain that refuses
// a request that a page of another site could have made, before anything looks at who is asking.
//
//   * `Host` must be one the server is meant to answer to (against DNS rebinding, which makes
//     the attacker's page and the server one origin). By name, the port ignored. 403
//     `host_not_allowed`.
//   * `Origin`, on a request that is not GET or HEAD and on a WebSocket upgrade, if there is one,
//     must name the same host and port as `Host` (the scheme is not compared: the daemon does not
//     know of the TLS in front of it) or be one of the allowed origins. `Origin: null` is
//     refused. 403 `origin_not_allowed`. A request without it is not a browser's: browsers send
//     it on those requests, and the session cookie is still needed.
//   * A request with a body has `Content-Type: application/json`, else 415: a form of another
//     site cannot send that, and a script that does needs a preflight, which is never answered.
//
// No CORS: nothing here, or anywhere in the daemon, sends an `Access-Control-*` header.
#ifndef WEBHMI_HTTP_GUARD_H
#define WEBHMI_HTTP_GUARD_H

#include <string>
#include <vector>

#include "webhmi/http/middleware.h"

namespace webhmi {
namespace http {

struct GuardConfig {
    // Host names (no port, no brackets for IPv6), in any case. Empty: localhost, 127.0.0.1, ::1.
    std::vector<std::string> allowed_hosts;
    // Origins as a browser writes them: `https://hmi.example`, lower case, no default port.
    std::vector<std::string> allowed_origins;
};

Middleware guard_requests(const GuardConfig& config);

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_GUARD_H
