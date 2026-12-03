// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Unpredictable bytes (session tokens, salts) and the text encodings they travel in.
#ifndef WEBHMI_SECURITY_RANDOM_H
#define WEBHMI_SECURITY_RANDOM_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace webhmi {
namespace security {

// Fills `out` from the kernel's generator: getrandom(2), or /dev/urandom where that call does
// not exist. False if neither gives all the bytes asked for; the caller must not go on with
// a value made of less (it fails closed).
bool random_bytes(void* out, std::size_t size);

// Base64 without padding: the standard alphabet, or with `url_safe` the one of URLs and cookies
// ('-' and '_'). One text per value: the decoder refuses padding, characters of the other
// alphabet and a last character whose unused bits are not zero, so that what was read is
// written back the same.
std::string base64_encode(const std::uint8_t* data, std::size_t size, bool url_safe);
bool base64_decode(std::string_view text, bool url_safe, std::vector<std::uint8_t>* out);

}  // namespace security
}  // namespace webhmi

#endif  // WEBHMI_SECURITY_RANDOM_H
