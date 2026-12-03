// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The users of the web side (docs/adr/0008): a text file, one line each,
//
//     name:pbkdf2-sha256$iterations$salt$hash:role
//
// with `#` comments and blank lines. Read once at start. A file that anyone but its owner
// can read or write is refused: it is the one secret on the device.
#ifndef WEBHMI_SECURITY_CREDENTIALS_H
#define WEBHMI_SECURITY_CREDENTIALS_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "webhmi/security/password.h"
#include "webhmi/security/role.h"

namespace webhmi {
namespace security {

constexpr std::size_t kMaxUsers           = 16;
constexpr std::size_t kMaxCredentialBytes = std::size_t{64} * 1024;
constexpr std::size_t kMaxUserName        = 32;

struct Credential {
    Role role = Role::kViewer;
    PasswordHash hash;
};

// A name is 1 to 32 characters of [a-z0-9._-].
bool valid_user_name(std::string_view name);

class Credentials {
public:
    // Parses the text of a file. False, with `*error` saying which line and why, if it has no
    // user, more than kMaxUsers, a name twice, or any line that is not a user.
    static bool parse(std::string_view text, Credentials* out, std::string* error);

    // Reads and parses a file, after checking it: a regular file, no link followed, no larger
    // than kMaxCredentialBytes, owned by the user the process runs as (or root) and with no
    // permission for the group or others. The check is made on the opened file, not on its
    // name, so that it cannot be swapped between the check and the read.
    static bool load_file(const std::string& path, Credentials* out, std::string* error);

    const Credential* find(std::string_view name) const;
    std::size_t size() const { return users_.size(); }
    // The most iterations of any user: what a login of an unknown user pays, so that it costs
    // the same as one of a known user.
    std::uint32_t max_iterations() const;
    // The user whose hash takes the most work to check; null if there are none.
    const Credential* costliest() const;

private:
    std::map<std::string, Credential, std::less<>> users_;
};

}  // namespace security
}  // namespace webhmi

#endif  // WEBHMI_SECURITY_CREDENTIALS_H
