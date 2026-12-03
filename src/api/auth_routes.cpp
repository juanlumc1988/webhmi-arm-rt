// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/api/auth_routes.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

#include "webhmi/http/cookie.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"
#include "webhmi/security/login.h"
#include "webhmi/security/role.h"
#include "webhmi/security/session.h"

namespace webhmi {
namespace api {

namespace {

using nlohmann::json;

http::Response ok_json(const json& body) {
    http::Response r = http::Response::json(200, body.dump());
    r.set_header("Cache-Control", "no-store");
    return r;
}

http::Response refused(int status, const char* code, const char* message,
                       std::uint32_t retry_after_s = 0) {
    http::Response r = http::Response::error(status, code, message);
    r.set_header("Cache-Control", "no-store");
    if (retry_after_s > 0) {
        r.set_header("Retry-After", std::to_string(retry_after_s));
    }
    return r;
}

// {"user": "...", "password": "..."} and nothing else.
bool parse_login(const std::string& body, std::string* user, std::string* password) {
    const json doc = json::parse(body, nullptr, /*allow_exceptions=*/false);
    if (!doc.is_object() || doc.size() != 2) {
        return false;
    }
    const auto u = doc.find("user");
    const auto p = doc.find("password");
    if (u == doc.end() || p == doc.end() || !u->is_string() || !p->is_string()) {
        return false;
    }
    *user     = u->get<std::string>();
    *password = p->get<std::string>();
    return true;
}

json identity_body(const std::string& user, security::Role role, const char* auth,
                   std::uint32_t idle_s) {
    json body;
    body["user"]           = user;
    body["role"]           = security::to_string(role);
    body["auth"]           = auth;
    body["idle_timeout_s"] = idle_s;
    return body;
}

}  // namespace

bool register_auth_routes(http::Router* router, security::LoginService* login,
                          security::SessionStore* sessions, const AuthRoutesConfig& config) {
    bool ok = true;
    if (login == nullptr || sessions == nullptr) {
        ok = router->add(http::Method::kGet, "/api/v1/auth/session", [](const http::Request& r) {
            return ok_json(identity_body("", r.identity.role, "none", 0));
        });
        return ok;
    }

    ok = router->add(
             http::Method::kPost, "/api/v1/auth/login",
             [login, sessions, config](const http::Request& request) {
                 if (request.body.size() > kMaxLoginBody) {
                     return refused(413, "payload_too_large", "the request body is too large");
                 }
                 std::string user;
                 std::string password;
                 if (!parse_login(request.body, &user, &password)) {
                     return refused(400, "invalid_request",
                                    "the body is {\"user\": \"...\", \"password\": \"...\"}");
                 }
                 const security::LoginResult result =
                     login->login(user, password, request.remote_address);
                 switch (result.outcome) {
                 case security::LoginResult::Outcome::kOk: {
                     if (request.note) {  // the record of this request says whose session it made
                         request.note->user    = result.session.user;
                         request.note->session = result.session.id;
                     }
                     http::Response r =
                         ok_json(identity_body(result.session.user, result.session.role, "password",
                                               sessions->config().idle_s));
                     r.set_header("Set-Cookie",
                                  http::session_cookie(result.token, config.cookie_secure));
                     return r;
                 }
                 case security::LoginResult::Outcome::kThrottled:
                     return refused(429, "too_many_attempts",
                                    "too many failed logins: wait and try again",
                                    result.retry_after_s);
                 case security::LoginResult::Outcome::kBusy:
                     return refused(503, "busy", "another login is being checked: try again",
                                    result.retry_after_s);
                 case security::LoginResult::Outcome::kUnavailable:
                     return refused(503, "unavailable", "a session could not be made", 1);
                 case security::LoginResult::Outcome::kBadCredentials:
                     break;
                 }
                 return refused(401, "invalid_credentials", "the user or the password is wrong");
             }) &&
         ok;

    ok = router->add(http::Method::kPost, "/api/v1/auth/logout",
                     [sessions, config](const http::Request& request) {
                         sessions->revoke(request.identity.session);
                         http::Response r = ok_json(json{{"logged_out", true}});
                         r.set_header("Set-Cookie", http::clearing_cookie(config.cookie_secure));
                         return r;
                     }) &&
         ok;

    ok = router->add(http::Method::kGet, "/api/v1/auth/session",
                     [sessions](const http::Request& request) {
                         return ok_json(identity_body(request.identity.user, request.identity.role,
                                                      "password", sessions->config().idle_s));
                     }) &&
         ok;
    return ok;
}

}  // namespace api
}  // namespace webhmi
