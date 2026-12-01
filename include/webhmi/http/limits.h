// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The step of the chain that refuses a request that is too big in a way a server
// library does not see. What the library knows (the size of the body, how long
// a client may be silent, how many connections) is the server's configuration,
// E3.4 applies it per profile. What is here is what is a policy of this
// application and must be the same whichever library sits behind it, E5 compares
// several: the length of the path, the headers, the query. Each is checked
// before anything else looks at the request.
//
// There is no "unlimited": a limit of 0 allows none of the thing, which is a
// meaningful setting (a header count of 0 refuses every request that has one).

#ifndef WEBHMI_HTTP_LIMITS_H
#define WEBHMI_HTTP_LIMITS_H

#include <cstddef>

#include "webhmi/http/middleware.h"

namespace webhmi {
namespace http {

struct LimitsConfig {
    // Characters of the path as received. The longest the cpp-httplib adapter
    // takes at all is the same 256 (its routing uses stack in proportion to the
    // path); a longer path is 414.
    std::size_t max_path_chars = 256;

    // Header fields, and the bytes of their names and values together: 431.
    std::size_t max_headers      = 64;
    std::size_t max_header_bytes = std::size_t{8} * 1024;

    // Distinct keys in the query: 400.
    std::size_t max_query_params = 32;
};

Middleware limit_requests(const LimitsConfig& config);

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_LIMITS_H
