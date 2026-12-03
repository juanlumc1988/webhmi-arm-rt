// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/forwarded.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"
#include "webhmi/net/address.h"

namespace webhmi {
namespace http {

namespace {

constexpr std::size_t kMaxForwardedChars = 1024;

std::string_view trim(std::string_view s) {
    const std::size_t a = s.find_first_not_of(" \t");
    if (a == std::string_view::npos) {
        return std::string_view();
    }
    return s.substr(a, s.find_last_not_of(" \t") - a + 1);
}

}  // namespace

std::optional<std::string> forwarded_client(const Request& request) {
    if (!net::is_loopback_ip(request.remote_address)) {
        return std::nullopt;
    }
    // The last field of this name: a proxy that appends a field of its own puts it last.
    std::string_view value;
    bool found = false;
    for (const auto& h : request.headers) {
        if (equals_ignore_case(h.first, "X-Forwarded-For")) {
            value = h.second;
            found = true;
        }
    }
    if (!found || value.size() > kMaxForwardedChars) {
        return std::nullopt;
    }
    const std::size_t comma = value.rfind(',');
    const std::string_view last =
        trim(comma == std::string_view::npos ? value : value.substr(comma + 1));
    if (!net::is_ip_literal(last)) {
        return std::nullopt;
    }
    return std::string(last);
}

Middleware resolve_client_address() {
    return [](const Request& request, const Handler& next) {
        const std::optional<std::string> client = forwarded_client(request);
        if (!client) {
            return next(request);
        }
        Request resolved        = request;
        resolved.remote_address = *client;
        return next(resolved);
    };
}

}  // namespace http
}  // namespace webhmi
