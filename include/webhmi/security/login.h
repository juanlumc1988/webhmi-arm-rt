// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Making a login (docs/adr/0008): who may try, the check of the password, and the session.
//
// * A client address that has failed five times in a row is refused for a time that doubles, from
//   1 s to 60 s, *before* any hash is computed: refusing costs nothing. There is no lock per user
//   name, since that would let anyone lock out the user they attack.
// * At most one password is checked at a time. The check is seconds of work on a small core and
//   a login that arrives meanwhile is told to come back at once (kBusy), instead of waiting while
//   it holds one of the few threads that serve.
// * A user who does not exist costs the same work as one who does, and gets the same answer.
#ifndef WEBHMI_SECURITY_LOGIN_H
#define WEBHMI_SECURITY_LOGIN_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

#include "webhmi/security/credentials.h"
#include "webhmi/security/password.h"
#include "webhmi/security/session.h"

namespace webhmi {
namespace security {

struct ThrottleConfig {
    std::uint32_t free_failures = 5;  // in a row, before anyone is refused
    std::uint32_t max_block_s   = 60;
    std::uint32_t forget_s      = 600;  // a key with no failure for this long is forgotten
    std::size_t max_keys        = 256;  // the one touched least recently goes
};

class LoginThrottle {
public:
    explicit LoginThrottle(const ThrottleConfig& config = ThrottleConfig(),
                           MonotonicMs clock            = steady_now_ms);

    // 0 if `key` may try; otherwise the seconds to wait (at least 1).
    std::uint32_t blocked_for_s(std::string_view key);
    void failure(std::string_view key);
    void success(std::string_view key);

    std::size_t keys() const;

private:
    struct Entry {
        std::uint32_t failures         = 0;
        std::uint64_t blocked_until_ms = 0;
        std::uint64_t last_ms          = 0;
    };
    void purge_locked(std::uint64_t now);

    const ThrottleConfig config_;
    const MonotonicMs clock_;
    mutable std::mutex mutex_;
    std::map<std::string, Entry, std::less<>> entries_;
};

struct LoginResult {
    enum class Outcome {
        kOk,
        kBadCredentials,  // the user or the password: it does not say which
        kThrottled,       // this client has failed too often: `retry_after_s`
        kBusy,            // another login is being checked: `retry_after_s` is 1
        kUnavailable      // no random bytes for a token
    };
    Outcome outcome = Outcome::kBadCredentials;
    std::string token;    // kOk
    SessionInfo session;  // kOk
    std::uint32_t retry_after_s = 0;
};

struct LoginCounters {
    std::uint64_t ok        = 0;
    std::uint64_t failed    = 0;
    std::uint64_t throttled = 0;
    std::uint64_t busy      = 0;
};

class LoginService {
public:
    using Verify = std::function<bool(std::string_view password, const PasswordHash& hash)>;

    // `sessions` and `throttle` are not owned and must outlive the service.
    LoginService(Credentials credentials, SessionStore* sessions, LoginThrottle* throttle,
                 Verify verify = verify_password);

    // `client` is what the throttle counts by (the client's address).
    LoginResult login(std::string_view user, std::string_view password, std::string_view client);

    LoginCounters counters() const;

private:
    const Credentials credentials_;
    PasswordHash filler_;  // what an unknown user is checked against: the costliest hash there is
    SessionStore* const sessions_;
    LoginThrottle* const throttle_;
    const Verify verify_;
    std::mutex verifying_;  // held while a password is checked
    mutable std::mutex counters_mutex_;
    LoginCounters counters_;
};

}  // namespace security
}  // namespace webhmi

#endif  // WEBHMI_SECURITY_LOGIN_H
