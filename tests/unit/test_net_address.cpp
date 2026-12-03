// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What counts as an address, and as the machine's own: the answers decide who is throttled, whom
// the daemon believes and whether it may be exposed without a login, so they are strict.

#include "webhmi/net/address.h"

#include <string>

#include <gtest/gtest.h>

using namespace webhmi::net;  // NOLINT(google-build-using-namespace)

TEST(NetAddress, AnIpv4LiteralIsAFourPartDottedQuad) {
    for (const char* ok : {"0.0.0.0", "1.2.3.4", "127.0.0.1", "255.255.255.255"}) {
        EXPECT_TRUE(is_ipv4_literal(ok)) << ok;
        EXPECT_TRUE(is_ip_literal(ok)) << ok;
        EXPECT_FALSE(is_ipv6_literal(ok)) << ok;
    }
    for (const char* bad :
         {"", "1.2.3", "1.2.3.4.5", "256.1.1.1", "1.2.3.-4", "a.b.c.d", " 1.2.3.4", "1.2.3.4 ",
          "1.2.3.4:80", "1.2.3.4/24", "localhost", "1..2.3"}) {
        EXPECT_FALSE(is_ipv4_literal(bad)) << "'" << bad << "'";
    }
}

TEST(NetAddress, AnIpv6LiteralHasNoBracketsAndNoZone) {
    for (const char* ok : {"::", "::1", "2001:db8::1", "fe80::1", "::ffff:127.0.0.1",
                           "0:0:0:0:0:0:0:1", "2001:DB8::1"}) {
        EXPECT_TRUE(is_ipv6_literal(ok)) << ok;
        EXPECT_TRUE(is_ip_literal(ok)) << ok;
        EXPECT_FALSE(is_ipv4_literal(ok)) << ok;
    }
    for (const char* bad : {"", "[::1]", "::1%eth0", "fe80::1%1", ":::", "1::2::3", "::g",
                            "12345::", " ::1", "::1 ", "::1/128", "localhost"}) {
        EXPECT_FALSE(is_ipv6_literal(bad)) << "'" << bad << "'";
    }
}

TEST(NetAddress, ABinaryZeroOrAnAbsurdLengthIsNotAnAddress) {
    EXPECT_FALSE(is_ip_literal(std::string("1.2.3.4\0", 8)));
    EXPECT_FALSE(is_ip_literal(std::string("::1\0x", 5)));
    EXPECT_FALSE(is_ip_literal(std::string(10000, '1')));
    EXPECT_FALSE(is_loopback_ip(std::string("127.0.0.1\0", 10)));
}

TEST(NetAddress, TheLoopbackIs127Slash8AndColonColonOneAndTheirMappedForms) {
    for (const char* yes : {"127.0.0.1", "127.0.0.2", "127.255.255.254", "::1", "0:0:0:0:0:0:0:1",
                            "::ffff:127.0.0.1", "::ffff:127.9.9.9"}) {
        EXPECT_TRUE(is_loopback_ip(yes)) << yes;
        EXPECT_TRUE(is_loopback_name(yes)) << yes;
    }
    for (const char* no :
         {"0.0.0.0", "126.255.255.255", "128.0.0.1", "10.0.0.1", "192.168.0.1", "::", "::2", "1::1",
          "::ffff:10.0.0.1", "::ffff:128.0.0.1", "2001:db8::1", "fe80::1", "", "localhost",
          "127.0.0.1 ", "[::1]", "127.1"}) {
        EXPECT_FALSE(is_loopback_ip(no)) << "'" << no << "'";
    }
}

TEST(NetAddress, LocalhostIsALoopbackNameInAnyCaseAndNothingNearIt) {
    for (const char* yes : {"localhost", "LOCALHOST", "LocalHost"}) {
        EXPECT_TRUE(is_loopback_name(yes)) << yes;
    }
    for (const char* no : {"localhost.", "localhost.example", "xlocalhost", "local", "", "0.0.0.0",
                           "hmi.example", "::", "127.0.0.1:80"}) {
        EXPECT_FALSE(is_loopback_name(no)) << "'" << no << "'";
    }
}
