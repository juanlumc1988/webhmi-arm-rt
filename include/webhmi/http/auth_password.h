// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The authenticator of mode `password` (docs/adr/0008): the API needs a session, found by the
// cookie, and the role of the session says what it may do.
//
//   public:     the files of the page (whatever is not under /api), `POST /api/v1/auth/login` and
//               `GET /api/v1/health` (liveness: "up" and nothing else)
//   viewer:     GET and HEAD under /api, and `POST /api/v1/auth/logout`
//   operator:   any other method under /api (the commands)
//
// A path nobody listed is an API path that needs `operator`: the rule fails closed.
#ifndef WEBHMI_HTTP_AUTH_PASSWORD_H
#define WEBHMI_HTTP_AUTH_PASSWORD_H

#include <string_view>

#include "webhmi/http/auth.h"
#include "webhmi/http/types.h"
#include "webhmi/security/role.h"
#include "webhmi/security/session.h"

namespace webhmi {
namespace http {

struct Access {
    bool open           = false;  // no session needed
    security::Role need = security::Role::kOperator;
};

// What a request needs. Decided on the path as it came, and a path that is not correctly
// percent-encoded is an API path: nothing is let through for being odd.
Access access_for(Method method, std::string_view path);

class PasswordAuthenticator final : public IAuthenticator {
public:
    // `sessions` is not owned and must outlive the authenticator.
    explicit PasswordAuthenticator(security::SessionStore* sessions) : sessions_(sessions) {}

    AuthResult check(const Request& request) override;

private:
    security::SessionStore* const sessions_;
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_AUTH_PASSWORD_H
