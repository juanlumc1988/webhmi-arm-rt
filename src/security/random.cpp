// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/security/random.h"

#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace webhmi {
namespace security {

namespace {

// 0: all of it; 1: the system call does not exist here; -1: it failed.
int fill_with_getrandom(std::uint8_t* out, std::size_t size) {
#ifdef SYS_getrandom
    while (size > 0) {
        const long got = ::syscall(SYS_getrandom, out, size, 0U);
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return errno == ENOSYS ? 1 : -1;
        }
        out += got;
        size -= static_cast<std::size_t>(got);
    }
    return 0;
#else
    (void)out;
    (void)size;
    return 1;
#endif
}

bool fill_from_urandom(std::uint8_t* out, std::size_t size) {
    const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    bool ok = true;
    while (size > 0) {
        const ssize_t got = ::read(fd, out, size);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            ok = false;
            break;
        }
        out += got;
        size -= static_cast<std::size_t>(got);
    }
    ::close(fd);
    return ok;
}

constexpr char kStandard[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr char kUrl[]      = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

}  // namespace

bool random_bytes(void* out, std::size_t size) {
    auto* bytes = static_cast<std::uint8_t*>(out);
    switch (fill_with_getrandom(bytes, size)) {
    case 0:
        return true;
    case 1:
        return fill_from_urandom(bytes, size);
    default:
        return false;
    }
}

std::string base64_encode(const std::uint8_t* data, std::size_t size, bool url_safe) {
    const char* alphabet = url_safe ? kUrl : kStandard;
    std::string out;
    out.reserve((size * 4 + 2) / 3);
    std::size_t i = 0;
    for (; i + 3 <= size; i += 3) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16) |
                                (static_cast<std::uint32_t>(data[i + 1]) << 8) | data[i + 2];
        out.push_back(alphabet[(v >> 18) & 63U]);
        out.push_back(alphabet[(v >> 12) & 63U]);
        out.push_back(alphabet[(v >> 6) & 63U]);
        out.push_back(alphabet[v & 63U]);
    }
    if (size - i == 1) {
        const std::uint32_t v = static_cast<std::uint32_t>(data[i]) << 16;
        out.push_back(alphabet[(v >> 18) & 63U]);
        out.push_back(alphabet[(v >> 12) & 63U]);
    } else if (size - i == 2) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16) |
                                (static_cast<std::uint32_t>(data[i + 1]) << 8);
        out.push_back(alphabet[(v >> 18) & 63U]);
        out.push_back(alphabet[(v >> 12) & 63U]);
        out.push_back(alphabet[(v >> 6) & 63U]);
    }
    return out;
}

bool base64_decode(std::string_view text, bool url_safe, std::vector<std::uint8_t>* out) {
    const char* alphabet = url_safe ? kUrl : kStandard;
    if (text.size() % 4 == 1) {
        return false;  // one character is only six bits: no byte
    }
    std::vector<std::uint8_t> bytes;
    bytes.reserve(text.size() * 3 / 4);
    std::uint32_t accumulator = 0;
    unsigned bits             = 0;
    for (const char c : text) {
        const char* at = c == '\0' ? nullptr : std::char_traits<char>::find(alphabet, 64, c);
        if (at == nullptr) {
            return false;
        }
        accumulator = (accumulator << 6) | static_cast<std::uint32_t>(at - alphabet);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes.push_back(static_cast<std::uint8_t>((accumulator >> bits) & 0xFFU));
        }
    }
    // The bits left over are the padding of the last group, and they must be zero.
    if (bits > 0 && (accumulator & ((1U << bits) - 1U)) != 0) {
        return false;
    }
    *out = std::move(bytes);
    return true;
}

}  // namespace security
}  // namespace webhmi
