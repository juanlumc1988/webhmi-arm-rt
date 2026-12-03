// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The routes of who is asking (docs/adr/0008):
//
//   POST /api/v1/auth/login    {"user","password"} -> 200 {user, role, idle_timeout_s} and the
//   cookie POST /api/v1/auth/logout                       -> 200, and the cookie is cleared GET
//   /api/v1/auth/session                      -> the identity the request has
//
// In mode `none` only the last exists, and it says there is no login.
#ifndef WEBHMI_API_AUTH_ROUTES_H
#define WEBHMI_API_AUTH_ROUTES_H

#include <cstddef>
#include <cstdint>

#include "webhmi/http/router.h"
#include "webhmi/security/login.h"
#include "webhmi/security/session.h"

namespace webhmi {
namespace api {

// A login body is a user and a password: more than this is not one.
constexpr std::size_t kMaxLoginBody = 1024;

struct AuthRoutesConfig {
    bool cookie_secure = true;
};

// With `login` and `sessions` null: mode `none` (`session` only). Otherwise mode `password`.
// Neither is owned; they must outlive the router.
bool register_auth_routes(http::Router* router, security::LoginService* login,
                          security::SessionStore* sessions, const AuthRoutesConfig& config);

}  // namespace api
}  // namespace webhmi

#endif  // WEBHMI_API_AUTH_ROUTES_H
