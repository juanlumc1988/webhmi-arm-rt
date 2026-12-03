// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The headers that tell a browser what a page may do (docs/adr/0008, section 4), on every
// response: the ones of the API, the errors, the refusals of the steps of the chain and the files
// of the page. One that a response already has is left as it is.
//
//   Content-Security-Policy     the page loads only its own scripts and styles and talks only to
//                               its own origin; nothing is inline
//   X-Content-Type-Options      nosniff
//   Referrer-Policy             no-referrer
//   X-Frame-Options             DENY (and `frame-ancestors 'none'` in the policy)
//   Cross-Origin-Resource-Policy same-origin
//
// There is no `Strict-Transport-Security`: the daemon does not know whether TLS is in front of it,
// and the proxy that does is the one to say it.
#ifndef WEBHMI_HTTP_SECURITY_HEADERS_H
#define WEBHMI_HTTP_SECURITY_HEADERS_H

#include "webhmi/http/middleware.h"

namespace webhmi {
namespace http {

extern const char* const kContentSecurityPolicy;

Middleware add_security_headers();

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_SECURITY_HEADERS_H
