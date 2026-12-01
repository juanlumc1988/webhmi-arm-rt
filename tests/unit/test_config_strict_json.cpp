// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The strict reading of JSON, on its own, below the configuration: what it refuses
// and where it says the fault is.

#include "strict_json.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "webhmi/config/config.h"

using namespace webhmi::config;  // NOLINT(google-build-using-namespace)
using nlohmann::json;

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
