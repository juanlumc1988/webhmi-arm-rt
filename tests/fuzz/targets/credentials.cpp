// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The credentials file and the string of a password hash: read at start from a file somebody
// edited, so whatever it holds is either a user table that is sound or an error that names the
// line.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "fuzz_input.h"
#include "webhmi/security/credentials.h"
#include "webhmi/security/password.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    namespace security = webhmi::security;
    const std::string_view text(reinterpret_cast<const char*>(data), size);

    security::PasswordHash hash;
    std::string error;
    if (security::parse_password_hash(text, &hash, &error)) {
        // What is accepted prints as what was read.
        const std::string printed = security::format_password_hash(hash);
        security::PasswordHash again;
        FUZZ_CHECK(security::parse_password_hash(printed, &again, &error));
        FUZZ_CHECK(security::format_password_hash(again) == printed);
    } else {
        FUZZ_CHECK(!error.empty());
    }

    security::Credentials users;
    if (security::Credentials::parse(text, &users, &error)) {
        FUZZ_CHECK(users.size() >= 1 && users.size() <= security::kMaxUsers);
        FUZZ_CHECK(users.costliest() != nullptr);
        FUZZ_CHECK(users.max_iterations() >= 1);
    } else {
        FUZZ_CHECK(!error.empty());
    }
    return 0;
}
