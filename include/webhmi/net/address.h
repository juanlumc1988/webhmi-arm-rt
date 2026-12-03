// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What the program needs to know about an address written as text: whether it is an IP literal and
// whether it is the machine's own. Strict on purpose: the address of a client decides who is
// throttled and who is believed, and "close enough" has no place there.
#ifndef WEBHMI_NET_ADDRESS_H
#define WEBHMI_NET_ADDRESS_H

#include <string_view>

namespace webhmi {
namespace net {

// A dotted quad (a.b.c.d, decimal, no leading zeros that make it octal).
bool is_ipv4_literal(std::string_view text);

// An IPv6 address as inet_pton reads it: no brackets, no zone ("fe80::1%eth0" is not one).
bool is_ipv6_literal(std::string_view text);

inline bool is_ip_literal(std::string_view text) {
    return is_ipv4_literal(text) || is_ipv6_literal(text);
}

// 127.0.0.0/8, ::1, and the IPv4 loopbacks written as IPv4-mapped (::ffff:127.0.0.1), which is
// what a dual-stack socket reports. False for anything that is not an IP literal.
bool is_loopback_ip(std::string_view text);

// "localhost" (in any case) or a loopback IP literal: what a server may listen on without being
// reachable from the network.
bool is_loopback_name(std::string_view text);

}  // namespace net
}  // namespace webhmi

#endif  // WEBHMI_NET_ADDRESS_H
