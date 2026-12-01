// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/limits.h"

#include <cstddef>

#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

Middleware limit_requests(const LimitsConfig& config) {
    return [config](const Request& request, const Handler& next) {
        if (request.path.size() > config.max_path_chars) {
            return Response::error(414, "uri_too_long", "the path is too long");
        }
        if (request.query.size() > config.max_query_params) {
            return Response::error(400, "bad_request", "the query has too many parameters");
        }
        if (request.headers.size() > config.max_headers) {
            return Response::error(431, "headers_too_large", "the request has too many headers");
        }
        std::size_t header_bytes = 0;
        for (const auto& h : request.headers) {
            header_bytes += h.first.size() + h.second.size();
        }
        if (header_bytes > config.max_header_bytes) {
            return Response::error(431, "headers_too_large", "the headers are too large");
        }
        return next(request);
    };
}

}  // namespace http
}  // namespace webhmi
