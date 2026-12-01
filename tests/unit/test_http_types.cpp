// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/types.h"

#include <map>
#include <string>

#include <gtest/gtest.h>

#include "http_test_util.h"

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::header_of;

TEST(HttpMethod, RoundTripsEveryMethodAndRefusesTheRest) {
    const Method all[] = {Method::kGet,   Method::kHead,   Method::kPost,   Method::kPut,
                          Method::kPatch, Method::kDelete, Method::kOptions};
    for (const Method m : all) {
        Method parsed = Method::kGet;
        ASSERT_TRUE(parse_method(to_string(m), &parsed)) << to_string(m);
        EXPECT_EQ(parsed, m);
    }
    Method out = Method::kPost;
    for (const char* bad :
         {"", "get", "Get", "GET ", " GET", "TRACE", "CONNECT", "PROPFIND", "GE"}) {
        EXPECT_FALSE(parse_method(bad, &out)) << "'" << bad << "'";
    }
    EXPECT_EQ(out, Method::kPost) << "a failed parse leaves the output alone";
}

TEST(HttpHeaders, NamesCompareWithoutRegardToCaseOnly) {
    EXPECT_TRUE(equals_ignore_case("Content-Type", "content-type"));
    EXPECT_TRUE(equals_ignore_case("", ""));
    EXPECT_FALSE(equals_ignore_case("Content-Type", "content-typ"));
    EXPECT_FALSE(equals_ignore_case("a", "b"));
    EXPECT_FALSE(equals_ignore_case("ab", "a"));
    EXPECT_FALSE(equals_ignore_case("x-y", "x_y"));
}

TEST(HttpRequest, FindsAHeaderWhateverItsCaseAndTakesTheFirst) {
    Request r;
    r.headers = {{"Accept", "text/html"}, {"X-Thing", "one"}, {"x-thing", "two"}};
    ASSERT_TRUE(r.header("accept").has_value());
    EXPECT_EQ(header_of(r, "ACCEPT"), "text/html");
    EXPECT_EQ(header_of(r, "X-THING"), "one");
    EXPECT_FALSE(r.header("Missing").has_value());
}

TEST(HttpResponse, SetHeaderReplacesAnExistingOneOfAnyCase) {
    Response r;
    r.set_header("Content-Type", "text/plain");
    r.set_header("X-A", "1");
    r.set_header("content-type", "application/json");
    ASSERT_EQ(r.headers.size(), 2U);
    EXPECT_EQ(header_of(r, "Content-Type"), "application/json");
    EXPECT_EQ(header_of(r, "x-a"), "1");
}

TEST(HttpResponse, JsonSetsTheTypeAndTheBody) {
    const Response r = Response::json(201, "{\"a\":1}");
    EXPECT_EQ(r.status, 201);
    EXPECT_EQ(r.body, "{\"a\":1}");
    EXPECT_EQ(header_of(r, "Content-Type"), "application/json");
}

TEST(HttpResponse, ErrorsHaveOneShapeAndEscapeTheirText) {
    const Response r = Response::error(404, "not_found", "no \"such\" thing\n");
    EXPECT_EQ(r.status, 404);
    EXPECT_EQ(r.body,
              "{\"error\":{\"code\":\"not_found\",\"message\":\"no \\\"such\\\" thing\\n\"}}");
    EXPECT_EQ(header_of(r, "Content-Type"), "application/json");
}

TEST(HttpReasonPhrase, KnowsTheStatusesTheApiUsesAndNothingElse) {
    for (const int status : {200, 304, 400, 401, 403, 404, 405, 413, 414, 426, 431, 500, 503}) {
        EXPECT_STRNE(reason_phrase(status), "") << status;
    }
    EXPECT_STREQ(reason_phrase(404), "Not Found");
    EXPECT_STREQ(reason_phrase(999), "");
}

TEST(PercentDecode, DecodesAnyCaseOfHexAndLeavesPlusAloneInPaths) {
    std::string out;
    ASSERT_TRUE(percent_decode("a%20b%2fc%2Fd", false, &out));
    EXPECT_EQ(out, "a b/c/d");
    ASSERT_TRUE(percent_decode("a+b", false, &out));
    EXPECT_EQ(out, "a+b") << "a plus is a plus in a path";
    ASSERT_TRUE(percent_decode("a+b", true, &out));
    EXPECT_EQ(out, "a b") << "and a space in a query";
    ASSERT_TRUE(percent_decode("", false, &out));
    EXPECT_EQ(out, "");
    ASSERT_TRUE(percent_decode("%C3%A9", false, &out));
    EXPECT_EQ(out, "\xC3\xA9") << "bytes are decoded as bytes, not interpreted";
}

TEST(PercentDecode, RefusesBadEncodingAndEmbeddedNul) {
    std::string out = "untouched";
    for (const char* bad : {"%", "%1", "%zz", "%1g", "a%", "a%2", "%%41", "%00", "abc%00def"}) {
        EXPECT_FALSE(percent_decode(bad, false, &out)) << bad;
    }
    EXPECT_EQ(out, "untouched") << "a failed decode leaves the output alone";
}

TEST(ParseQuery, SplitsDecodesAndKeepsTheFirstOfARepeatedKey) {
    std::map<std::string, std::string> q;
    ASSERT_TRUE(parse_query("a=1&b=two%20words&c&a=2&d=x+y", &q));
    EXPECT_EQ(q.size(), 4U);
    EXPECT_EQ(q["a"], "1");
    EXPECT_EQ(q["b"], "two words");
    EXPECT_EQ(q["c"], "") << "a key with no '=' has an empty value";
    EXPECT_EQ(q["d"], "x y");
}

TEST(ParseQuery, EmptyAndOddlyShapedQueriesAreTolerated) {
    std::map<std::string, std::string> q;
    ASSERT_TRUE(parse_query("", &q));
    EXPECT_TRUE(q.empty());
    ASSERT_TRUE(parse_query("&&a=1&&", &q));
    EXPECT_EQ(q.size(), 1U);
    ASSERT_TRUE(parse_query("a=b=c", &q));
    EXPECT_EQ(q["a"], "b=c") << "only the first '=' separates";
    ASSERT_TRUE(parse_query("=v", &q));
    EXPECT_EQ(q[""], "v");
}

TEST(ParseQuery, RefusesBadEncodingAnywhereAndLeavesTheOutputAlone) {
    std::map<std::string, std::string> q = {{"keep", "me"}};
    EXPECT_FALSE(parse_query("a=%zz", &q));
    EXPECT_FALSE(parse_query("%zz=1", &q));
    EXPECT_FALSE(parse_query("ok=1&bad=%", &q));
    EXPECT_EQ(q.size(), 1U);
    EXPECT_EQ(q["keep"], "me");
}

TEST(JsonEscape, EscapesWhatJsonRequiresAndPassesUtf8Through) {
    EXPECT_EQ(json_escape("plain"), "plain");
    EXPECT_EQ(json_escape("a\"b\\c"), "a\\\"b\\\\c");
    EXPECT_EQ(json_escape("l1\nl2\r\tend"), "l1\\nl2\\r\\tend");
    EXPECT_EQ(json_escape(std::string("\x01\x1f", 2)), "\\u0001\\u001f");
    EXPECT_EQ(json_escape(std::string("nul\0in", 6)), "nul\\u0000in");
    EXPECT_EQ(json_escape("\xC3\xA9\xE2\x82\xAC"), "\xC3\xA9\xE2\x82\xAC");
    EXPECT_EQ(json_escape("/"), "/") << "a slash needs no escape";
    EXPECT_EQ(json_escape(""), "");
}
