// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The step of the chain that decides who may ask. Today the only authenticator
// allows everyone, and that is on purpose: the daemon listens on the loopback by
// default, and what authentication is (a password hash, a session, a token) is a
// decision that belongs to E6.1. What is here is the place it plugs into, and the
// guarantee that choosing anything else does not quietly fall back to allowing
// everyone.

#ifndef WEBHMI_HTTP_AUTH_H
#define WEBHMI_HTTP_AUTH_H

#include <memory>
#include <string>
#include <utility>

#include "webhmi/http/middleware.h"
#include "webhmi/http/types.h"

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

    static AuthResult allow() { return {}; }
    static AuthResult unauthorized(std::string challenge = std::string()) {
        AuthResult r;
        r.outcome   = Outcome::kUnauthorized;
        r.challenge = std::move(challenge);
        return r;
    }
    static AuthResult forbidden() {
        AuthResult r;
        r.outcome = Outcome::kForbidden;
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

// Allows every request: authentication switched off.
class AllowAllAuthenticator final : public IAuthenticator {
public:
    AuthResult check(const Request& /*request*/) override { return AuthResult::allow(); }
};

// The step: asks `authenticator` and either passes the request on or answers 401
// or 403 itself. Fails closed: an authenticator that throws, or a null one, is
// a 500, and the request does not go on. `authenticator` must outlive the chain.
Middleware authenticate(IAuthenticator* authenticator);

// The authenticator for a mode named in the configuration. Only "none" exists
// yet. A mode that is not known is an error and gives null, so that a
// configuration asking for protection that is not there stops the daemon at
// start-up and does not run open.
std::unique_ptr<IAuthenticator> make_authenticator(const std::string& mode, std::string* error);

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_AUTH_H
