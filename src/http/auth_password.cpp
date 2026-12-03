// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/auth_password.h"

#include <string>
#include <string_view>

#include "webhmi/http/auth.h"
#include "webhmi/http/cookie.h"
#include "webhmi/http/types.h"
#include "webhmi/security/role.h"
#include "webhmi/security/session.h"

namespace webhmi {
namespace http {

namespace {

constexpr std::string_view kLogin  = "/api/v1/auth/login";
constexpr std::string_view kLogout = "/api/v1/auth/logout";
constexpr std::string_view kHealth = "/api/v1/health";

bool is_api(std::string_view path) {
    std::string decoded;
    if (!percent_decode(path, false, &decoded)) {
        return true;
    }
    for (char& c : decoded) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return decoded == "/api" || decoded.compare(0, 5, "/api/") == 0;
}

}  // namespace

Access access_for(Method method, std::string_view path) {
    Access access;
    if (!is_api(path)) {
        access.open = true;  // the files of the page
        access.need = security::Role::kViewer;
        return access;
    }
    const bool read = method == Method::kGet || method == Method::kHead;
    if (method == Method::kPost && path == kLogin) {
        access.open = true;
        access.need = security::Role::kViewer;
    } else if (read && path == kHealth) {
        access.open = true;
        access.need = security::Role::kViewer;
    } else if (method == Method::kPost && path == kLogout) {
        access.need = security::Role::kViewer;
    } else if (read) {
        access.need = security::Role::kViewer;
    }
    return access;
}

AuthResult PasswordAuthenticator::check(const Request& request) {
    const Access access = access_for(request.method, request.path);
    if (access.open) {
        return AuthResult::allow();
    }
    const std::optional<std::string_view> header = request.header("Cookie");
    const std::optional<std::string_view> token =
        header ? find_cookie(*header, kSessionCookie) : std::nullopt;
    security::SessionInfo session;
    if (!token || !sessions_->validate(*token, &session)) {
        return AuthResult::unauthorized();
    }
    Identity who;
    who.authenticated = true;
    who.user          = session.user;
    who.role          = session.role;
    who.session       = session.id;
    if (!security::allows(session.role, access.need)) {
        return AuthResult::forbidden(std::move(who));
    }
    return AuthResult::allow(std::move(who));
}

}  // namespace http
}  // namespace webhmi
