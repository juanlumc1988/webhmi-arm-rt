// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The two pieces the configuration is built from, on their own: the strict reading
// of JSON, and the laying of one document over another. Through load_config() the
// base of a merge is always a profile, whose lists are empty, so how a non-empty
// list is treated can only be seen here.

#include "strict_json.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "webhmi/config/config.h"

using namespace webhmi::config;  // NOLINT(google-build-using-namespace)
using nlohmann::json;

namespace {

json merged(const char* base, const char* overrides) {
    json b = json::parse(base);
    merge_into(&b, json::parse(overrides));
    return b;
}

}  // namespace

TEST(StrictJsonMerge, ObjectsMergeKeyByKeyAtEveryDepth) {
    EXPECT_EQ(merged(R"({"a":{"x":1,"y":2},"b":3})", R"({"a":{"y":9,"z":4}})"),
              json::parse(R"({"a":{"x":1,"y":9,"z":4},"b":3})"));
    EXPECT_EQ(merged(R"({"a":{"b":{"c":1,"d":2}}})", R"({"a":{"b":{"c":5}}})"),
              json::parse(R"({"a":{"b":{"c":5,"d":2}}})"));
}

TEST(StrictJsonMerge, AnArrayReplacesAnArrayAndIsNeverAppendedTo) {
    EXPECT_EQ(merged(R"({"cpus":[0,1,2]})", R"({"cpus":[7]})"), json::parse(R"({"cpus":[7]})"));
    EXPECT_EQ(merged(R"({"cpus":[0,1,2]})", R"({"cpus":[]})"), json::parse(R"({"cpus":[]})"))
        << "an empty list is a value: it clears";
    EXPECT_EQ(merged(R"({"cpus":[]})", R"({"cpus":[1,2]})"), json::parse(R"({"cpus":[1,2]})"));
}

TEST(StrictJsonMerge, AScalarReplacesAndWhatChangesKindReplacesToo) {
    EXPECT_EQ(merged(R"({"a":1})", R"({"a":2})"), json::parse(R"({"a":2})"));
    EXPECT_EQ(merged(R"({"a":{"x":1}})", R"({"a":5})"), json::parse(R"({"a":5})"))
        << "an object replaced by a scalar (a later check says it must be an object)";
    EXPECT_EQ(merged(R"({"a":5})", R"({"a":{"x":1}})"), json::parse(R"({"a":{"x":1}})"));
    EXPECT_EQ(merged(R"({"a":[1]})", R"({"a":{"x":1}})"), json::parse(R"({"a":{"x":1}})"));
}

TEST(StrictJsonMerge, KeysOnlyInOneSideAreKeptAndNothingIsLost) {
    EXPECT_EQ(merged(R"({"a":1})", R"({"b":2})"), json::parse(R"({"a":1,"b":2})"));
    EXPECT_EQ(merged(R"({"a":1})", "{}"), json::parse(R"({"a":1})"));
    EXPECT_EQ(merged("{}", R"({"a":{"b":1}})"), json::parse(R"({"a":{"b":1}})"));
}

TEST(StrictJsonParse, AcceptsOrdinaryJsonAndLeavesTheOutputAloneOnFailure) {
    json out = "untouched";
    std::vector<Diagnostic> problems;
    EXPECT_TRUE(parse_strict(R"({"a":[1,2,{"b":"c"}],"d":true})", &out, &problems));
    EXPECT_TRUE(problems.empty());
    EXPECT_TRUE(out.is_object());

    json kept = "untouched";
    EXPECT_FALSE(parse_strict(R"({"a":1,"a":2})", &kept, &problems));
    EXPECT_EQ(kept, "untouched");
    EXPECT_FALSE(problems.empty());
}

TEST(StrictJsonParse, AKeyIsOnlyARepeatInsideTheSameObject) {
    json out;
    std::vector<Diagnostic> problems;
    EXPECT_TRUE(
        parse_strict(R"({"a":{"x":1},"b":{"x":2},"c":[{"x":3},{"x":4}]})", &out, &problems));
    EXPECT_FALSE(parse_strict(R"({"c":[{"x":3,"x":4}]})", &out, &problems));
    ASSERT_FALSE(problems.empty());
    EXPECT_EQ(problems.back().path, "c[0].x") << "and the path says where, through the array";
}

TEST(StrictJsonParse, EveryProblemIsFoundNotJustTheFirst) {
    json out;
    std::vector<Diagnostic> problems;
    EXPECT_FALSE(parse_strict(R"({"a":null,"b":{"x":1,"x":2},"c":[null]})", &out, &problems));
    EXPECT_EQ(problems.size(), 3U);
}
