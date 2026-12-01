// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// A configuration is a profile with a file laid over it: which profile, what the
// file changes, and what it does not.

#include "webhmi/config/config.h"

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "config_test_util.h"

using namespace webhmi::config;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::describe;
using webhmi::testing_support::has_problem_at;
using webhmi::testing_support::with;

TEST(ConfigLayers, AnEmptyObjectIsTheDefaultProfile) {
    const LoadResult r = load_config("{}");
    ASSERT_TRUE(r.ok()) << describe(r);
    EXPECT_EQ(r.config.profile, "shared");
    EXPECT_EQ(r.config.server.threads, 2U);
    EXPECT_EQ(to_json(r.config), to_json(load_profile("shared").config));
}

TEST(ConfigLayers, TheFileNamesItsProfile) {
    for (const char* name : {"dedicated", "minimal", "shared"}) {
        const LoadResult r = load_config(std::string(R"({"profile":")") + name + R"("})");
        ASSERT_TRUE(r.ok()) << name << describe(r);
        EXPECT_EQ(r.config.profile, name);
        EXPECT_EQ(to_json(r.config), to_json(load_profile(name).config));
    }
}

TEST(ConfigLayers, ASectionChangesOnlyTheKeysItContains) {
    const LoadResult r = load_config(with("server", "port", "9000"));
    ASSERT_TRUE(r.ok()) << describe(r);
    const Config shared = load_profile("shared").config;
    EXPECT_EQ(r.config.server.port, 9000);
    EXPECT_EQ(r.config.server.threads, shared.server.threads) << "the rest of the section stays";
    EXPECT_EQ(r.config.server.listen, shared.server.listen);
    EXPECT_EQ(r.config.telemetry.rate_hz, shared.telemetry.rate_hz) << "other sections untouched";
}

TEST(ConfigLayers, TheOverridesLieOverTheNamedProfileNotOverTheDefault) {
    const LoadResult r = load_config(R"({"profile":"minimal","server":{"port":9000}})");
    ASSERT_TRUE(r.ok()) << describe(r);
    EXPECT_EQ(r.config.server.threads, 1U) << "minimal's, not shared's";
    EXPECT_EQ(r.config.resources.nice, 19U);
    EXPECT_EQ(r.config.server.port, 9000);
}

TEST(ConfigLayers, AnArrayReplacesWhatItIsGivenForAndIsNotMergedIntoIt) {
    const LoadResult r = load_config(with("resources", "cpu_affinity", "[2,3]"));
    ASSERT_TRUE(r.ok()) << describe(r);
    EXPECT_EQ(r.config.resources.cpu_affinity, (std::vector<std::uint32_t>{2, 3}));

    const LoadResult again =
        load_config(R"({"profile":"dedicated","resources":{"cpu_affinity":[1]}})");
    EXPECT_EQ(again.config.resources.cpu_affinity, (std::vector<std::uint32_t>{1}));

    const LoadResult empty = load_config(with("resources", "cpu_affinity", "[]"));
    ASSERT_TRUE(empty.ok());
    EXPECT_TRUE(empty.config.resources.cpu_affinity.empty());
}

TEST(ConfigLayers, TheSchemaKeyIsAllowedAndIgnored) {
    const LoadResult r = load_config(
        R"({"$schema":"https://example.invalid/webhmi-config.schema.json","profile":"minimal"})");
    ASSERT_TRUE(r.ok()) << describe(r);
    EXPECT_EQ(r.config.profile, "minimal");
    EXPECT_TRUE(has_problem_at(load_config(R"({"$schema":3})"), "$schema"));
}

TEST(ConfigLayers, TheProfileMustBeAStringNamingAProfile) {
    EXPECT_FALSE(load_config(R"({"profile":3})").ok());
    EXPECT_FALSE(load_config(R"({"profile":["shared"]})").ok());
    const LoadResult r = load_config(R"({"profile":"Dedicated"})");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(has_problem_at(r, "profile"));
}

TEST(ConfigLayers, ToJsonNamesTheProfileAndAFileMadeOfItIsTheSameConfiguration) {
    for (const char* text :
         {"{}", R"({"profile":"minimal","server":{"port":9}})",
          R"({"profile":"dedicated","resources":{"cpu_affinity":[3,1,2],"scheduler":"batch"}})"}) {
        const LoadResult first = load_config(text);
        ASSERT_TRUE(first.ok()) << text << describe(first);
        const std::string written = to_json(first.config);
        EXPECT_NE(written.find("\"profile\": \"" + first.config.profile + "\""), std::string::npos);
        const LoadResult again = load_config(written);
        ASSERT_TRUE(again.ok()) << written << describe(again);
        EXPECT_EQ(again.config.profile, first.config.profile);
        EXPECT_EQ(to_json(again.config), written);
    }
}

TEST(ConfigLayers, TheTwoKeysThatAreNotSettingsAreNotKnownKeysAnywhereElse) {
    EXPECT_FALSE(load_config(R"({"server":{"profile":"minimal"}})").ok());
    EXPECT_FALSE(load_config(R"({"server":{"$schema":"x"}})").ok());
}
