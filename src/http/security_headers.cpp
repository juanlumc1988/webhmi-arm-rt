// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/security_headers.h"

#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

const char* const kContentSecurityPolicy =
    "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' data:; "
    "font-src 'self'; connect-src 'self'; base-uri 'none'; form-action 'self'; "
    "frame-ancestors 'none'";

Middleware add_security_headers() {
    return [](const Request& request, const Handler& next) {
        Response response = next(request);
        const struct {
            const char* name;
            const char* value;
        } headers[] = {{"Content-Security-Policy", kContentSecurityPolicy},
                       {"X-Content-Type-Options", "nosniff"},
                       {"Referrer-Policy", "no-referrer"},
                       {"X-Frame-Options", "DENY"},
                       {"Cross-Origin-Resource-Policy", "same-origin"}};
        for (const auto& h : headers) {
            if (!response.header(h.name)) {
                response.set_header(h.name, h.value);
            }
        }
        return response;
    };
}

}  // namespace http
}  // namespace webhmi
