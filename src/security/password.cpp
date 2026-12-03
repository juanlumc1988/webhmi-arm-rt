// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/security/password.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "webhmi/security/random.h"
#include "webhmi/security/sha256.h"

namespace webhmi {
namespace security {

namespace {

constexpr std::string_view kScheme = "pbkdf2-sha256";

bool fail(std::string* error, const std::string& why) {
    if (error != nullptr) {
        *error = why;
    }
    return false;
}

}  // namespace

bool parse_password_hash(std::string_view text, PasswordHash* out, std::string* error) {
    // scheme $ iterations $ salt $ hash
    std::string_view parts[4];
    std::size_t count = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '$') {
            if (count == 4) {
                return fail(error, "too many '$' in the hash");
            }
            parts[count++] = text.substr(start, i - start);
            start          = i + 1;
        }
    }
    if (count != 4) {
        return fail(error, "the hash is not scheme$iterations$salt$hash");
    }
    if (parts[0] != kScheme) {
        return fail(error, "the scheme is not pbkdf2-sha256");
    }
    const std::string_view digits = parts[1];
    if (digits.empty() || digits.size() > 8 || digits.front() == '0' ||
        !std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return fail(error, "the iterations are not a plain decimal number");
    }
    std::uint32_t iterations = 0;
    for (const char c : digits) {
        iterations = iterations * 10U + static_cast<std::uint32_t>(c - '0');
    }
    if (iterations < kMinIterations || iterations > kMaxIterations) {
        return fail(error, "the iterations are not from " + std::to_string(kMinIterations) +
                               " to " + std::to_string(kMaxIterations));
    }
    PasswordHash hash;
    hash.iterations = iterations;
    if (!base64_decode(parts[2], false, &hash.salt) || hash.salt.size() < kMinSalt ||
        hash.salt.size() > kMaxSalt) {
        return fail(error, "the salt is not base64 of 16 to 64 bytes");
    }
    std::vector<std::uint8_t> digest;
    if (!base64_decode(parts[3], false, &digest) || digest.size() != kSha256Size) {
        return fail(error, "the hash is not base64 of 32 bytes");
    }
    std::copy(digest.begin(), digest.end(), hash.hash.begin());
    *out = std::move(hash);
    return true;
}

std::string format_password_hash(const PasswordHash& hash) {
    std::string out(kScheme);
    out += '$' + std::to_string(hash.iterations) + '$';
    out += base64_encode(hash.salt.data(), hash.salt.size(), false);
    out += '$';
    out += base64_encode(hash.hash.data(), hash.hash.size(), false);
    return out;
}

bool make_password_hash(std::string_view password, std::uint32_t iterations, PasswordHash* out) {
    if (iterations < kMinIterations || iterations > kMaxIterations || password.empty() ||
        password.size() > kMaxPasswordBytes) {
        return false;
    }
    PasswordHash hash;
    hash.iterations = iterations;
    hash.salt.assign(kMinSalt, 0);
    if (!random_bytes(hash.salt.data(), hash.salt.size())) {
        return false;
    }
    const std::string_view salt(reinterpret_cast<const char*>(hash.salt.data()), hash.salt.size());
    if (!pbkdf2_hmac_sha256(password, salt, iterations, hash.hash.data(), hash.hash.size())) {
        return false;
    }
    *out = std::move(hash);
    return true;
}

bool verify_password(std::string_view password, const PasswordHash& hash) {
    if (password.size() > kMaxPasswordBytes || hash.salt.empty()) {
        return false;
    }
    const std::string_view salt(reinterpret_cast<const char*>(hash.salt.data()), hash.salt.size());
    Sha256Digest derived{};
    if (!pbkdf2_hmac_sha256(password, salt, hash.iterations, derived.data(), derived.size())) {
        return false;
    }
    const bool same = constant_time_equal(derived.data(), hash.hash.data(), derived.size());
    secure_zero(derived.data(), derived.size());
    return same;
}

}  // namespace security
}  // namespace webhmi
