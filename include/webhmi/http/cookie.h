// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The session cookie (docs/adr/0008): read from a request, and written for a response.
#ifndef WEBHMI_HTTP_COOKIE_H
#define WEBHMI_HTTP_COOKIE_H

#include <optional>
#include <string>
#include <string_view>

namespace webhmi {
namespace http {

constexpr const char* kSessionCookie = "webhmi_session";

// The value of the first cookie called `name` in a Cookie header ("a=1; b=2"), as it is written,
// with nothing taken off but the spaces around it. Nothing if there is none, or if the header
// is longer than 4096 bytes (no browser sends that much).
std::optional<std::string_view> find_cookie(std::string_view header, std::string_view name);

// The Set-Cookie value that gives a client its session: not readable by scripts, never sent with a
// request from another site, only under /api (the page's files need no cookie), and with `Secure`
// unless `secure` is false.
std::string session_cookie(std::string_view token, bool secure);

// The one that takes it away.
std::string clearing_cookie(bool secure);

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_COOKIE_H
