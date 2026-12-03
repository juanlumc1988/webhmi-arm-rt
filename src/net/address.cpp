// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/net/address.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace webhmi {
namespace net {

namespace {

constexpr std::size_t kMaxAddressChars = 45;  // INET6_ADDRSTRLEN - 1

bool parse(int family, std::string_view text, void* out) {
    if (text.empty() || text.size() > kMaxAddressChars ||
        text.find('\0') != std::string_view::npos) {
        return false;
    }
    const std::string copy(text);
    return ::inet_pton(family, copy.c_str(), out) == 1;
}

}  // namespace

bool is_ipv4_literal(std::string_view text) {
    in_addr a{};
    return parse(AF_INET, text, &a);
}

bool is_ipv6_literal(std::string_view text) {
    in6_addr a{};
    return parse(AF_INET6, text, &a);
}

bool is_loopback_ip(std::string_view text) {
    in_addr v4{};
    if (parse(AF_INET, text, &v4)) {
        return (ntohl(v4.s_addr) >> 24) == 127U;
    }
    in6_addr v6{};
    if (!parse(AF_INET6, text, &v6)) {
        return false;
    }
    const std::uint8_t* b = v6.s6_addr;
    bool leading_zeros    = true;
    for (int i = 0; i < 15; ++i) {
        leading_zeros = leading_zeros && b[i] == 0;
    }
    if (leading_zeros && b[15] == 1) {
        return true;  // ::1
    }
    bool mapped = true;
    for (int i = 0; i < 10; ++i) {
        mapped = mapped && b[i] == 0;
    }
    return mapped && b[10] == 0xff && b[11] == 0xff && b[12] == 127;
}

bool is_loopback_name(std::string_view text) {
    constexpr std::string_view kLocalhost = "localhost";
    if (text.size() == kLocalhost.size()) {
        bool same = true;
        for (std::size_t i = 0; i < text.size(); ++i) {
            const char c =
                text[i] >= 'A' && text[i] <= 'Z' ? static_cast<char>(text[i] - 'A' + 'a') : text[i];
            same = same && c == kLocalhost[i];
        }
        if (same) {
            return true;
        }
    }
    return is_loopback_ip(text);
}

}  // namespace net
}  // namespace webhmi
