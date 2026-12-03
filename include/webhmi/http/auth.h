// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The step of the chain that decides who may ask, and the guarantee that choosing a mode that
// does not exist does not quietly fall back to allowing everyone. The modes are `none`, where
// nobody is asked and every request is anonymous with the role of the configuration (a viewer
// unless it says otherwise), and `password`, where there is a login and a session
// (auth_password.h). docs/adr/0008.
#ifndef WEBHMI_HTTP_AUTH_H
#define WEBHMI_HTTP_AUTH_H

#include <memory>
#include <string>
#include <utility>

#include "webhmi/http/middleware.h"
#include "webhmi/http/types.h"
#include "webhmi/security/role.h"

namespace webhmi {
namespace http {

struct AuthResult {
    enum class Outcome {
        kAllow,
        kUnauthorized,  // 401: who is asking is not known, or not proved
        kForbidden      // 403: known, and not allowed this
    };

    Outcome outcome = Outcome::kAllow;
    // For 401: the value of the WWW-Authenticate header, which says how to
    // authenticate. Empty sends none.
    std::string challenge;
    // For kAllow: who it is. The step puts it in the request that goes on. For kForbidden: who
    // was refused, if it is known (it is only written into the record of the request).
    Identity identity;

    static AuthResult allow(Identity who = Identity()) {
        AuthResult r;
        r.identity = std::move(who);
        return r;
    }
    static AuthResult unauthorized(std::string challenge = std::string()) {
        AuthResult r;
        r.outcome   = Outcome::kUnauthorized;
        r.challenge = std::move(challenge);
        return r;
    }
    // `who` is who was refused, if it is known (a session of the wrong role): the answer does
    // not say it, and the record of the requests does.
    static AuthResult forbidden(Identity who = Identity()) {
        AuthResult r;
        r.outcome  = Outcome::kForbidden;
        r.identity = std::move(who);
        return r;
    }
};

class IAuthenticator {
public:
    IAuthenticator()                                 = default;
    IAuthenticator(const IAuthenticator&)            = delete;
    IAuthenticator& operator=(const IAuthenticator&) = delete;
    virtual ~IAuthenticator()                        = default;

    // May be called from several threads at once. It sees the whole request, so
    // it can allow some paths (a liveness probe) and not others.
    virtual AuthResult check(const Request& request) = 0;
};

// Allows every request, as an anonymous user with `role`: authentication switched off.
class AllowAllAuthenticator final : public IAuthenticator {
public:
    explicit AllowAllAuthenticator(security::Role role = security::Role::kViewer) : role_(role) {}
    AuthResult check(const Request& /*request*/) override {
        Identity who;
        who.role = role_;
        return AuthResult::allow(std::move(who));
    }

private:
    security::Role role_;
};

// The step: asks `authenticator` and either passes the request on, with the identity it found,
// or answers 401 or 403 itself. Fails closed: an authenticator that throws, or a null one, is
// a 500, and the request does not go on. `authenticator` must outlive the chain.
Middleware authenticate(IAuthenticator* authenticator);

// The authenticator for a mode that has no state to it: "none", for which `anonymous` is what
// a request may do. A mode that is not known (and "password", which the daemon builds with its
// users and sessions) is an error and gives null, so that a configuration asking for protection
// that is not there stops the daemon at start-up and does not run open.
std::unique_ptr<IAuthenticator> make_authenticator(const std::string& mode,
                                                   security::Role anonymous, std::string* error);

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_AUTH_H
