// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/cookie.h"

#include <string>

#include <gtest/gtest.h>

namespace webhmi {
namespace http {
namespace {

TEST(FindCookie, TheValueOfTheNamedOne) {
    EXPECT_EQ(find_cookie("webhmi_session=abc", "webhmi_session"), "abc");
    EXPECT_EQ(find_cookie("a=1; webhmi_session=abc; b=2", "webhmi_session"), "abc");
    EXPECT_EQ(find_cookie("a=1;webhmi_session=abc;b=2", "webhmi_session"), "abc");
    EXPECT_EQ(find_cookie("  webhmi_session = abc  ;x=y", "webhmi_session"), "abc");
    EXPECT_EQ(find_cookie("webhmi_session=", "webhmi_session"), "") << "present and empty";
    EXPECT_EQ(find_cookie("webhmi_session=a=b", "webhmi_session"), "a=b") << "the first '=' splits";
}

TEST(FindCookie, NothingWhenItIsNotThere) {
    EXPECT_FALSE(find_cookie("", "webhmi_session"));
    EXPECT_FALSE(find_cookie("a=1; b=2", "webhmi_session"));
    EXPECT_FALSE(find_cookie("xwebhmi_session=abc", "webhmi_session")) << "a longer name is not it";
    EXPECT_FALSE(find_cookie("webhmi_sessionx=abc", "webhmi_session"));
    EXPECT_FALSE(find_cookie("webhmi_session", "webhmi_session")) << "no '='";
    EXPECT_FALSE(find_cookie("WEBHMI_SESSION=abc", "webhmi_session")) << "names are case-sensitive";
    EXPECT_FALSE(find_cookie("a=1", ""));
}

TEST(FindCookie, TheFirstOfTwoWinsAndAHugeHeaderIsNoCookie) {
    EXPECT_EQ(find_cookie("webhmi_session=first; webhmi_session=second", "webhmi_session"),
              "first");
    EXPECT_FALSE(find_cookie("webhmi_session=" + std::string(5000, 'a'), "webhmi_session"));
}

TEST(SessionCookie, CannotBeReadByScriptsOrSentFromAnotherSite) {
    const std::string c = session_cookie("TOKEN", true);
    EXPECT_EQ(c, "webhmi_session=TOKEN; Path=/api; HttpOnly; SameSite=Strict; Secure");
    EXPECT_EQ(session_cookie("TOKEN", false),
              "webhmi_session=TOKEN; Path=/api; HttpOnly; SameSite=Strict");
}

TEST(SessionCookie, TheClearingOneExpiresAtOnceWithTheSameAttributes) {
    EXPECT_EQ(clearing_cookie(true),
              "webhmi_session=; Max-Age=0; Path=/api; HttpOnly; SameSite=Strict; Secure");
    EXPECT_EQ(clearing_cookie(false),
              "webhmi_session=; Max-Age=0; Path=/api; HttpOnly; SameSite=Strict");
}

}  // namespace
}  // namespace http
}  // namespace webhmi
