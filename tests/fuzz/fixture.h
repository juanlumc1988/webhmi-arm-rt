// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What the targets that drive the routes need: the routes of mode `password` over a user whose
// password is "pw", checked by a quick function (the real hash costs seconds and is not what is
// being fuzzed), and a session made for it. A fresh one for each input, so that what the inputs
// before did (the throttle, the sessions) cannot change what this one does: a crash found is a
// crash that reproduces from its file alone.

#ifndef WEBHMI_TESTS_FUZZ_FIXTURE_H
#define WEBHMI_TESTS_FUZZ_FIXTURE_H

#include <string>
#include <string_view>
#include <utility>

#include "fuzz_input.h"
#include "webhmi/api/auth_routes.h"
#include "webhmi/api/fake_bridge.h"
#include "webhmi/api/routes.h"
#include "webhmi/http/auth_password.h"
#include "webhmi/http/router.h"
#include "webhmi/security/credentials.h"
#include "webhmi/security/login.h"
#include "webhmi/security/session.h"

namespace webhmi {
namespace fuzz {

struct PasswordSite {
    PasswordSite() {
        security::Credentials users;
        std::string error;
        const std::string hash =
            "pbkdf2-sha256$100000$" + std::string(22, 'A') + "$" + std::string(43, 'A');
        FUZZ_CHECK(security::Credentials::parse("ana:" + hash + ":operator\n", &users, &error));
        sessions = std::make_unique<security::SessionStore>(security::SessionConfig());
        throttle = std::make_unique<security::LoginThrottle>();
        login    = std::make_unique<security::LoginService>(
            std::move(users), sessions.get(), throttle.get(),
            [](std::string_view password, const security::PasswordHash&) {
                return password == "pw";
            });
        authenticator = std::make_unique<http::PasswordAuthenticator>(sessions.get());
        FUZZ_CHECK(api::register_routes(&router, &bridge, api::ApiConfig()));
        FUZZ_CHECK(api::register_auth_routes(&router, login.get(), sessions.get(),
                                             api::AuthRoutesConfig()));
    }

    // The cookie of a session of "ana", an operator.
    std::string valid_cookie() const {
        std::string token;
        security::SessionInfo info;
        FUZZ_CHECK(sessions->create("ana", security::Role::kOperator, &token, &info));
        return "webhmi_session=" + token;
    }

    api::FakeBridge bridge;
    http::Router router;
    std::unique_ptr<security::SessionStore> sessions;
    std::unique_ptr<security::LoginThrottle> throttle;
    std::unique_ptr<security::LoginService> login;
    std::unique_ptr<http::PasswordAuthenticator> authenticator;
};

}  // namespace fuzz
}  // namespace webhmi

#endif  // WEBHMI_TESTS_FUZZ_FIXTURE_H
