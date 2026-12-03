// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The primitives the login needs, written here so that the one use TLS would have brought a
// library in for does not (docs/adr/0008): SHA-256 (FIPS 180-4), HMAC (RFC 2104) and PBKDF2
// (RFC 8018). Small, free of the byte order of the machine, and checked in the tests against
// the published vectors and against an independent implementation, on every architecture the
// CI builds.
#ifndef WEBHMI_SECURITY_SHA256_H
#define WEBHMI_SECURITY_SHA256_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace webhmi {
namespace security {

constexpr std::size_t kSha256Size = 32;
using Sha256Digest                = std::array<std::uint8_t, kSha256Size>;

class Sha256 {
public:
    Sha256() { reset(); }

    void reset();
    void update(const void* data, std::size_t size);
    void update(std::string_view data) { update(data.data(), data.size()); }
    // Ends the message. The object has to be reset() before it is used for another.
    Sha256Digest finish();

private:
    void compress(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> block_{};
    std::size_t used_    = 0;  // bytes in block_
    std::uint64_t total_ = 0;  // bytes of the message so far
};

Sha256Digest sha256(std::string_view data);

Sha256Digest hmac_sha256(std::string_view key, std::string_view data);

// PBKDF2 with HMAC-SHA-256: fills `out` with `out_len` bytes. False, and nothing written, when
// `iterations` is 0, `out_len` is 0 or more than a derivation can give (2^32-1 blocks).
bool pbkdf2_hmac_sha256(std::string_view password, std::string_view salt, std::uint32_t iterations,
                        std::uint8_t* out, std::size_t out_len);

// True if the `size` bytes at `a` and at `b` are equal. Takes the same time whatever they are:
// it does not stop at the first difference, which would tell a client how much of a secret it
// guessed. The sizes are not secret.
bool constant_time_equal(const void* a, const void* b, std::size_t size);

// Overwrites memory with zeros in a way the optimiser may not remove.
void secure_zero(void* data, std::size_t size);

}  // namespace security
}  // namespace webhmi

#endif  // WEBHMI_SECURITY_SHA256_H
