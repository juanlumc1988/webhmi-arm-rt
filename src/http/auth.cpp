// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/auth.h"

#include <memory>
#include <string>

#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

Middleware authenticate(IAuthenticator* authenticator) {
    return [authenticator](const Request& request, const Handler& next) {
        if (authenticator == nullptr) {
            return Response::error(500, "internal_error", "the request could not be processed");
        }
        // A throw is not caught here: the chain turns it into a 500 and the
        // request does not pass, which is the safe way for this to fail.
        const AuthResult result = authenticator->check(request);
        switch (result.outcome) {
        case AuthResult::Outcome::kAllow:
            return next(request);
        case AuthResult::Outcome::kUnauthorized: {
            Response r = Response::error(401, "unauthorized", "authentication is required");
            if (!result.challenge.empty()) {
                r.set_header("WWW-Authenticate", result.challenge);
            }
            return r;
        }
        case AuthResult::Outcome::kForbidden:
            return Response::error(403, "forbidden", "this is not allowed");
        }
        return Response::error(500, "internal_error", "the request could not be processed");
    };
}

std::unique_ptr<IAuthenticator> make_authenticator(const std::string& mode, std::string* error) {
    if (mode == "none") {
        return std::make_unique<AllowAllAuthenticator>();
    }
    if (error != nullptr) {
        *error = "authentication mode '" + mode + "' is not available (the modes are: none)";
    }
    return nullptr;
}

}  // namespace http
}  // namespace webhmi
