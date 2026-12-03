// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What a user may do (docs/adr/0008): a viewer reads, an operator reads and sends commands.
#ifndef WEBHMI_SECURITY_ROLE_H
#define WEBHMI_SECURITY_ROLE_H

#include <string_view>

namespace webhmi {
namespace security {

// In order of what they may do: a role may do whatever the ones before it may.
enum class Role { kViewer = 0, kOperator = 1 };

constexpr bool allows(Role have, Role need) {
    return static_cast<int>(have) >= static_cast<int>(need);
}

constexpr const char* to_string(Role role) {
    return role == Role::kOperator ? "operator" : "viewer";
}

// "viewer" or "operator", nothing else (no case folding, no spaces).
constexpr bool parse_role(std::string_view text, Role* out) {
    if (text == "viewer") {
        *out = Role::kViewer;
        return true;
    }
    if (text == "operator") {
        *out = Role::kOperator;
        return true;
    }
    return false;
}

}  // namespace security
}  // namespace webhmi

#endif  // WEBHMI_SECURITY_ROLE_H
