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

TEST(Version, MatchesTheCMakeProjectVersion) {
    EXPECT_STREQ(webhmi::version(), WEBHMI_EXPECTED_VERSION);
}

TEST(Version, IsThreeDottedNumbers) {
    const char* v = webhmi::version();
    ASSERT_NE(v, nullptr);

    int dots   = 0;
    bool digit = false;
    for (const char* p = v; *p != '\0'; ++p) {
        if (*p == '.') {
            EXPECT_TRUE(digit) << "empty component in " << v;
            ++dots;
            digit = false;
        } else {
            EXPECT_TRUE(std::isdigit(static_cast<unsigned char>(*p))) << "bad character in " << v;
            digit = true;
        }
    }
    EXPECT_TRUE(digit) << "trailing dot in " << v;
    EXPECT_EQ(dots, 2) << v;
}

TEST(Version, HasStaticStorage) {
    // The same pointer every time: nothing is built per call.
    EXPECT_EQ(webhmi::version(), webhmi::version());
    EXPECT_GT(std::strlen(webhmi::version()), 0u);
}
