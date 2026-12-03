// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/guard.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"
#include "webhmi/net/address.h"

namespace webhmi {
namespace http {

namespace {

constexpr std::size_t kMaxAuthorityChars = 255;

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

bool all_digits(std::string_view s) {
    return !s.empty() &&
           std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// `host[:port]` as it is in `Host` and in an origin: the name (an IPv6 address without its
// brackets) and the authority in lower case. Nothing else is one: no userinfo, no path, no
// space, no control character.
struct Authority {
    std::string name;
    std::string text;
};

// "[::1]" or "[::1]:8080" into the address and the port (empty if there is none).
bool split_bracketed(const std::string& text, std::string* name, std::string* port) {
    const std::size_t close = text.find(']');
    if (close == std::string::npos) {
        return false;
    }
    *name = text.substr(1, close - 1);
    if (!net::is_ipv6_literal(*name)) {
        return false;
    }
    if (close + 1 != text.size()) {
        if (text[close + 1] != ':') {
            return false;
        }
        *port = text.substr(close + 2);
        if (!all_digits(*port)) {
            return false;
        }
    }
    return true;
}

// "name" or "name:8080" into the name and the port (empty if there is none).
bool split_named(const std::string& text, std::string* name, std::string* port) {
    const std::size_t colon = text.find(':');
    *name                   = text.substr(0, colon);
    if (colon != std::string::npos) {
        *port = text.substr(colon + 1);
        if (!all_digits(*port)) {
            return false;
        }
    }
    const auto allowed = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
    };
    return !name->empty() && std::all_of(name->begin(), name->end(), allowed);
}

bool parse_authority(std::string_view in, Authority* out) {
    if (in.empty() || in.size() > kMaxAuthorityChars) {
        return false;
    }
    const std::string text = lower(in);
    std::string name;
    std::string port;
    if (!(text[0] == '[' ? split_bracketed(text, &name, &port) : split_named(text, &name, &port))) {
        return false;
    }
    if (!port.empty() && (port.size() > 5 || std::stoi(port) > 65535)) {
        return false;
    }
    out->name = std::move(name);
    out->text = text;
    return true;
}

// How many header fields of this name there are.
std::size_t count(const Request& request, std::string_view name) {
    return static_cast<std::size_t>(
        std::count_if(request.headers.begin(), request.headers.end(),
                      [&](const auto& h) { return equals_ignore_case(h.first, name); }));
}

bool wants_websocket(const Request& request) {
    for (const auto& h : request.headers) {
        if (!equals_ignore_case(h.first, "Upgrade")) {
            continue;
        }
        // A list of protocols, as the header allows.
        const std::string value = lower(h.second);
        std::size_t start       = 0;
        while (start <= value.size()) {
            std::size_t end         = value.find(',', start);
            end                     = end == std::string::npos ? value.size() : end;
            const std::string token = value.substr(start, end - start);
            const std::size_t first = token.find_first_not_of(" \t");
            const std::size_t last  = token.find_last_not_of(" \t");
            if (first != std::string::npos &&
                token.substr(first, last - first + 1) == "websocket") {
                return true;
            }
            start = end + 1;
        }
    }
    return false;
}

// `application/json`, with at most the parameter `charset=utf-8`.
bool is_json_content_type(std::string_view value) {
    const std::string text = lower(value);
    const std::size_t semi = text.find(';');
    const auto trim        = [](const std::string& s) {
        const std::size_t a = s.find_first_not_of(" \t");
        const std::size_t b = s.find_last_not_of(" \t");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    if (trim(text.substr(0, semi)) != "application/json") {
        return false;
    }
    if (semi == std::string::npos) {
        return true;
    }
    const std::string param = trim(text.substr(semi + 1));
    return param == "charset=utf-8" || param == "charset=\"utf-8\"";
}

Response refused(int status, const char* code, const char* message) {
    return Response::error(status, code, message);
}

// Exactly one Host, and one that is served.
bool host_is_served(const Request& request, const std::set<std::string>& hosts, Authority* host) {
    const auto header = request.header("Host");
    return count(request, "Host") == 1 && header && parse_authority(*header, host) &&
           hosts.count(host->name) != 0;
}

// The authority of the page's own origin (either scheme) is the one that was asked for.
bool is_own_origin(const std::string& text, const Authority& host) {
    bool same = false;
    Authority from;
    for (const char* scheme : {"http://", "https://"}) {
        const std::string prefix = scheme;
        if (text.compare(0, prefix.size(), prefix) == 0 &&
            parse_authority(std::string_view(text).substr(prefix.size()), &from)) {
            same = from.text == host.text;
        }
    }
    return same;
}

// What a browser says about where the page came from: none (a client that is not a browser), the
// page's own, or one that is listed.
bool origin_is_acceptable(const Request& request, const Authority& host,
                          const std::set<std::string>& origins) {
    if (count(request, "Origin") > 1) {
        return false;
    }
    const auto origin = request.header("Origin");
    if (!origin) {
        return true;
    }
    const std::string text = lower(*origin);
    return is_own_origin(text, host) || origins.count(text) != 0;
}

// A body is JSON, said once.
bool body_type_is_acceptable(const Request& request) {
    if (request.body.empty()) {
        return true;
    }
    const auto type = request.header("Content-Type");
    return count(request, "Content-Type") == 1 && type && is_json_content_type(*type);
}

}  // namespace

Middleware guard_requests(const GuardConfig& config) {
    std::set<std::string> hosts;
    for (const std::string& h : config.allowed_hosts) {
        hosts.insert(lower(h));
    }
    if (hosts.empty()) {
        hosts = {"localhost", "127.0.0.1", "::1"};
    }
    std::set<std::string> origins;
    for (const std::string& o : config.allowed_origins) {
        origins.insert(lower(o));
    }

    return [hosts, origins](const Request& request, const Handler& next) {
        Authority host;
        if (!host_is_served(request, hosts, &host)) {
            return refused(403, "host_not_allowed", "this host is not served here");
        }
        const bool reads = request.method == Method::kGet || request.method == Method::kHead;
        if ((!reads || wants_websocket(request)) && !origin_is_acceptable(request, host, origins)) {
            return refused(403, "origin_not_allowed", "this origin is not allowed");
        }
        if (!body_type_is_acceptable(request)) {
            return refused(415, "unsupported_media_type", "the body has to be application/json");
        }
        return next(request);
    };
}

}  // namespace http
}  // namespace webhmi
