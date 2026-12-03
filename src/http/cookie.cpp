// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/cookie.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace webhmi {
namespace http {

namespace {

constexpr std::size_t kMaxCookieHeader = 4096;

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

std::string attributes(bool secure) {
    return std::string("; Path=/api; HttpOnly; SameSite=Strict") + (secure ? "; Secure" : "");
}

}  // namespace

std::optional<std::string_view> find_cookie(std::string_view header, std::string_view name) {
    if (header.size() > kMaxCookieHeader || name.empty()) {
        return std::nullopt;
    }
    std::size_t start = 0;
    while (start <= header.size()) {
        std::size_t end = header.find(';', start);
        if (end == std::string_view::npos) {
            end = header.size();
        }
        const std::string_view pair = trim(header.substr(start, end - start));
        const std::size_t equals    = pair.find('=');
        if (equals != std::string_view::npos && trim(pair.substr(0, equals)) == name) {
            return trim(pair.substr(equals + 1));
        }
        start = end + 1;
    }
    return std::nullopt;
}

std::string session_cookie(std::string_view token, bool secure) {
    return std::string(kSessionCookie) + "=" + std::string(token) + attributes(secure);
}

std::string clearing_cookie(bool secure) {
    return std::string(kSessionCookie) + "=; Max-Age=0" + attributes(secure);
}

}  // namespace http
}  // namespace webhmi
