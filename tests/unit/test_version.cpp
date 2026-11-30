// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/core/version.h"

#include <cctype>
#include <cstring>

#include <gtest/gtest.h>

// These tests are deliberately about the wiring rather than about version
// logic: that the library is found, linked, built with the standard the ADR
// chose, and that a definition set in CMake reaches the code.

static_assert(__cplusplus >= 201703L, "the application is built as C++17 (docs/adr/0001)");

namespace {

// "major.minor.patch": exactly three non-empty runs of digits, separated by dots.
bool is_dotted_triple(const char* s) {
    int components = 0;
    bool in_digits = false;
    for (; *s != '\0'; ++s) {
        if (std::isdigit(static_cast<unsigned char>(*s)) != 0) {
            if (!in_digits) {
                ++components;
            }
            in_digits = true;
        } else if (*s == '.' && in_digits) {
            in_digits = false;
        } else {
            return false;
        }
    }
    return in_digits && components == 3;
}

}  // namespace

TEST(Version, MatchesTheCMakeProjectVersion) {
    EXPECT_STREQ(webhmi::version(), WEBHMI_EXPECTED_VERSION);
}

TEST(Version, IsThreeDottedNumbers) {
    EXPECT_TRUE(is_dotted_triple(webhmi::version())) << webhmi::version();
}

TEST(Version, ParserRejectsMalformedStrings) {
    // The helper above is what makes the previous test meaningful, so check it.
    EXPECT_TRUE(is_dotted_triple("0.0.0"));
    EXPECT_TRUE(is_dotted_triple("12.345.6"));
    EXPECT_FALSE(is_dotted_triple(""));
    EXPECT_FALSE(is_dotted_triple("1.2"));
    EXPECT_FALSE(is_dotted_triple("1.2.3.4"));
    EXPECT_FALSE(is_dotted_triple("1..3"));
    EXPECT_FALSE(is_dotted_triple(".1.2"));
    EXPECT_FALSE(is_dotted_triple("1.2."));
    EXPECT_FALSE(is_dotted_triple("1.2.x"));
}

TEST(Version, HasStaticStorage) {
    // The same pointer every time: nothing is built per call.
    EXPECT_EQ(webhmi::version(), webhmi::version());
    EXPECT_GT(std::strlen(webhmi::version()), 0U);
}
