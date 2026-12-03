// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// A password as it is kept (docs/adr/0008): PBKDF2-HMAC-SHA256 with a salt, in one line of text,
//
//     pbkdf2-sha256$<iterations>$<salt, base64>$<hash, base64>
//
// where the base64 is the standard alphabet without padding. The reader is strict, so that
// a file cannot say less than the scheme needs: at least 100 000 iterations, a salt of 16 to 64
// bytes, a hash of the 32 bytes of the digest.
#ifndef WEBHMI_SECURITY_PASSWORD_H
#define WEBHMI_SECURITY_PASSWORD_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "webhmi/security/sha256.h"

namespace webhmi {
namespace security {

constexpr std::uint32_t kMinIterations     = 100000;
constexpr std::uint32_t kMaxIterations     = 10000000;  // what a file may ask of a login
constexpr std::uint32_t kDefaultIterations = 600000;
constexpr std::size_t kMinSalt             = 16;
constexpr std::size_t kMaxSalt             = 64;
constexpr std::size_t kMaxPasswordBytes    = 256;

struct PasswordHash {
    std::uint32_t iterations = 0;
    std::vector<std::uint8_t> salt;
    Sha256Digest hash{};
};

// False with `*error` saying what is wrong when `text` is not exactly such a line.
bool parse_password_hash(std::string_view text, PasswordHash* out, std::string* error);
std::string format_password_hash(const PasswordHash& hash);

// A new hash with a random salt of 16 bytes. False if the iterations are out of range, the
// password is empty or too long, or there are no random bytes.
bool make_password_hash(std::string_view password, std::uint32_t iterations, PasswordHash* out);

// Whether `password` is the one that `hash` was made from. The comparison takes the same time
// whatever the password is; the derivation takes `iterations` of work, which is the point.
bool verify_password(std::string_view password, const PasswordHash& hash);

}  // namespace security
}  // namespace webhmi

#endif  // WEBHMI_SECURITY_PASSWORD_H
