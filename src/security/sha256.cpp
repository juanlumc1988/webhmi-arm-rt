// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/security/sha256.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace webhmi {
namespace security {

namespace {

constexpr std::array<std::uint32_t, 64> kRound = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

constexpr std::uint32_t rotr(std::uint32_t x, unsigned n) {
    return (x >> n) | (x << (32U - n));
}

constexpr std::size_t kBlock = 64;

}  // namespace

void Sha256::reset() {
    state_ = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
              0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    used_  = 0;
    total_ = 0;
}

void Sha256::compress(const std::uint8_t* block) {
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i) {
        // Read a byte at a time: the same on every byte order, and no unaligned access.
        w[i] = (static_cast<std::uint32_t>(block[4 * i]) << 24) |
               (static_cast<std::uint32_t>(block[4 * i + 1]) << 16) |
               (static_cast<std::uint32_t>(block[4 * i + 2]) << 8) |
               static_cast<std::uint32_t>(block[4 * i + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i]                   = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];
    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t big1  = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t ch    = (e & f) ^ (~e & g);
        const std::uint32_t temp1 = h + big1 + ch + kRound[i] + w[i];
        const std::uint32_t big0  = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t maj   = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = big0 + maj;
        h                         = g;
        g                         = f;
        f                         = e;
        e                         = d + temp1;
        d                         = c;
        c                         = b;
        b                         = a;
        a                         = temp1 + temp2;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
    secure_zero(w.data(), sizeof(w));
}

void Sha256::update(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    total_ += size;
    while (size > 0) {
        if (used_ == 0 && size >= kBlock) {
            compress(bytes);
            bytes += kBlock;
            size -= kBlock;
            continue;
        }
        const std::size_t take = std::min(size, kBlock - used_);
        std::memcpy(block_.data() + used_, bytes, take);
        used_ += take;
        bytes += take;
        size -= take;
        if (used_ == kBlock) {
            compress(block_.data());
            used_ = 0;
        }
    }
}

Sha256Digest Sha256::finish() {
    const std::uint64_t bits = total_ * 8U;
    block_[used_++]          = 0x80;
    if (used_ > kBlock - 8) {
        std::memset(block_.data() + used_, 0, kBlock - used_);
        compress(block_.data());
        used_ = 0;
    }
    std::memset(block_.data() + used_, 0, kBlock - 8 - used_);
    for (std::size_t i = 0; i < 8; ++i) {
        block_[kBlock - 1 - i] = static_cast<std::uint8_t>(bits >> (8U * i));
    }
    compress(block_.data());
    Sha256Digest out{};
    for (std::size_t i = 0; i < 8; ++i) {
        out[4 * i]     = static_cast<std::uint8_t>(state_[i] >> 24);
        out[4 * i + 1] = static_cast<std::uint8_t>(state_[i] >> 16);
        out[4 * i + 2] = static_cast<std::uint8_t>(state_[i] >> 8);
        out[4 * i + 3] = static_cast<std::uint8_t>(state_[i]);
    }
    used_ = 0;
    secure_zero(block_.data(), block_.size());
    return out;
}

Sha256Digest sha256(std::string_view data) {
    Sha256 h;
    h.update(data);
    return h.finish();
}

namespace {

// HMAC with the two padded keys already absorbed, so that PBKDF2 pays two compressions per
// iteration and not four.
class HmacKey {
public:
    explicit HmacKey(std::string_view key) {
        std::array<std::uint8_t, kBlock> k{};
        if (key.size() > kBlock) {
            const Sha256Digest d = sha256(key);
            std::copy(d.begin(), d.end(), k.begin());
        } else {
            std::copy(key.begin(), key.end(), k.begin());
        }
        std::array<std::uint8_t, kBlock> pad{};
        for (std::size_t i = 0; i < kBlock; ++i) {
            pad[i] = static_cast<std::uint8_t>(k[i] ^ 0x36U);
        }
        inner_.update(pad.data(), pad.size());
        for (std::size_t i = 0; i < kBlock; ++i) {
            pad[i] = static_cast<std::uint8_t>(k[i] ^ 0x5cU);
        }
        outer_.update(pad.data(), pad.size());
        secure_zero(k.data(), k.size());
        secure_zero(pad.data(), pad.size());
    }
    ~HmacKey() {
        secure_zero(&inner_, sizeof(inner_));
        secure_zero(&outer_, sizeof(outer_));
    }
    HmacKey(const HmacKey&)            = delete;
    HmacKey& operator=(const HmacKey&) = delete;

    Sha256 begin() const { return inner_; }
    Sha256Digest end(Sha256 inner) const {
        const Sha256Digest d = inner.finish();
        Sha256 outer         = outer_;
        outer.update(d.data(), d.size());
        return outer.finish();
    }

private:
    Sha256 inner_;
    Sha256 outer_;
};

}  // namespace

Sha256Digest hmac_sha256(std::string_view key, std::string_view data) {
    const HmacKey k(key);
    Sha256 inner = k.begin();
    inner.update(data);
    return k.end(inner);
}

bool pbkdf2_hmac_sha256(std::string_view password, std::string_view salt, std::uint32_t iterations,
                        std::uint8_t* out, std::size_t out_len) {
    constexpr std::uint64_t kMaxBlocks = 0xFFFFFFFFULL;
    if (iterations == 0 || out_len == 0 || out == nullptr ||
        (out_len + kSha256Size - 1) / kSha256Size > kMaxBlocks) {
        return false;
    }
    const HmacKey key(password);
    std::uint32_t index = 0;
    std::size_t done    = 0;
    while (done < out_len) {
        ++index;
        const std::array<std::uint8_t, 4> be = {
            static_cast<std::uint8_t>(index >> 24), static_cast<std::uint8_t>(index >> 16),
            static_cast<std::uint8_t>(index >> 8), static_cast<std::uint8_t>(index)};
        Sha256 first = key.begin();
        first.update(salt);
        first.update(be.data(), be.size());
        Sha256Digest u = key.end(first);
        Sha256Digest t = u;
        for (std::uint32_t i = 1; i < iterations; ++i) {
            Sha256 inner = key.begin();
            inner.update(u.data(), u.size());
            u = key.end(inner);
            for (std::size_t j = 0; j < kSha256Size; ++j) {
                t[j] = static_cast<std::uint8_t>(t[j] ^ u[j]);
            }
        }
        const std::size_t take = std::min(kSha256Size, out_len - done);
        std::memcpy(out + done, t.data(), take);
        done += take;
        secure_zero(u.data(), u.size());
        secure_zero(t.data(), t.size());
    }
    return true;
}

bool constant_time_equal(const void* a, const void* b, std::size_t size) {
    const volatile std::uint8_t* pa = static_cast<const volatile std::uint8_t*>(a);
    const volatile std::uint8_t* pb = static_cast<const volatile std::uint8_t*>(b);
    std::uint8_t difference         = 0;
    for (std::size_t i = 0; i < size; ++i) {
        difference = static_cast<std::uint8_t>(difference | (pa[i] ^ pb[i]));
    }
    return difference == 0;
}

void secure_zero(void* data, std::size_t size) {
    volatile std::uint8_t* p = static_cast<volatile std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        p[i] = 0;
    }
}

}  // namespace security
}  // namespace webhmi
