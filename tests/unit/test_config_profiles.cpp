// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/config/profiles.h"

#include <cstddef>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "golden.h"
#include "webhmi/config/config.h"

using namespace webhmi::config;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::matches_golden;

namespace {

Config profile(const std::string& name) {
    const LoadResult r = load_profile(name);
    EXPECT_TRUE(r.ok()) << name << ": " << (r.ok() ? "" : format(r.problems.front()));
    return r.config;
}

}  // namespace

TEST(ConfigProfiles, TheThreeProfilesExistInAFixedOrder) {
    EXPECT_EQ(profile_names(), (std::vector<std::string>{"dedicated", "minimal", "shared"}));
    EXPECT_STREQ(kDefaultProfile, "shared");
    EXPECT_TRUE(profile_json(kDefaultProfile, nullptr));
}

TEST(ConfigProfiles, EveryProfileLoadsAndValidatesOnItsOwn) {
    for (const std::string& name : profile_names()) {
        const LoadResult r = load_profile(name);
        ASSERT_TRUE(r.ok()) << name << ": " << (r.ok() ? "" : format(r.problems.front()));
        EXPECT_EQ(r.config.profile, name);
        EXPECT_TRUE(validate(r.config).empty()) << name;
    }
}

TEST(ConfigProfiles, TheTextOfAProfileIsAvailableAndIsWhatLoads) {
    for (const std::string& name : profile_names()) {
        std::string text;
        ASSERT_TRUE(profile_json(name, &text)) << name;
        // The text of a profile is a file like any other. With no `profile` key it
        // is laid over the default profile, but it gives every value, so what comes
        // out is the profile itself, under the default's name.
        const LoadResult loaded = load_config(text);
        ASSERT_TRUE(loaded.ok()) << name;
        std::string as_loaded        = to_json(loaded.config);
        const std::string wrong_name = std::string(R"("profile": ")") + kDefaultProfile + '"';
        const std::size_t at         = as_loaded.find(wrong_name);
        ASSERT_NE(at, std::string::npos);
        as_loaded.replace(at, wrong_name.size(), R"("profile": ")" + name + '"');
        EXPECT_EQ(as_loaded, to_json(profile(name))) << name;
    }
    std::string text;
    EXPECT_FALSE(profile_json("nonexistent", &text));
    EXPECT_TRUE(profile_json("shared", nullptr)) << "the text is optional";
}

TEST(ConfigProfiles, ANonexistentProfileIsAnErrorThatNamesTheOnesThatExist) {
    for (const char* name :
         {"nonexistent", "Shared", "SHARED", "", " shared", "shared ", "dedicated2"}) {
        const LoadResult r = load_profile(name);
        ASSERT_FALSE(r.ok()) << "'" << name << "'";
        ASSERT_EQ(r.problems.size(), 1U);
        EXPECT_EQ(r.problems[0].path, "profile");
        EXPECT_NE(r.problems[0].message.find("dedicated, minimal, shared"), std::string::npos)
            << r.problems[0].message;
    }
}

// The reason there are three: each is more restrained than the one before on every
// axis that costs the machine something. A change to the figures that breaks this
// order is a change to what the profiles mean.
TEST(ConfigProfiles, EachIsMoreRestrainedThanTheOneBeforeOnEveryCostlyAxis) {
    const Config dedicated = profile("dedicated");
    const Config shared    = profile("shared");
    const Config minimal   = profile("minimal");

    EXPECT_GT(dedicated.server.threads, shared.server.threads);
    EXPECT_GT(shared.server.threads, minimal.server.threads);
    EXPECT_EQ(minimal.server.threads, 1U) << "minimal is one thread";

    EXPECT_GT(dedicated.server.max_connections, shared.server.max_connections);
    EXPECT_GT(shared.server.max_connections, minimal.server.max_connections);

    EXPECT_GT(dedicated.server.max_body_bytes, shared.server.max_body_bytes);
    EXPECT_GT(shared.server.max_body_bytes, minimal.server.max_body_bytes);

    EXPECT_GT(dedicated.telemetry.rate_hz, shared.telemetry.rate_hz);
    EXPECT_GT(shared.telemetry.rate_hz, minimal.telemetry.rate_hz);
    EXPECT_GT(dedicated.telemetry.max_websockets, shared.telemetry.max_websockets);
    EXPECT_GT(shared.telemetry.max_websockets, minimal.telemetry.max_websockets);

    EXPECT_LT(dedicated.resources.nice, shared.resources.nice);
    EXPECT_LT(shared.resources.nice, minimal.resources.nice);
    EXPECT_EQ(minimal.resources.nice, 19U) << "minimal is the lowest priority there is";
}

// What must be true of every profile, whatever the figures: the defaults are the
// safe ones, and none can be a way to starve the real-time side.
TEST(ConfigProfiles, NoProfileExposesTheDaemonOrCompetesWithTheRealTimeSide) {
    for (const std::string& name : profile_names()) {
        const Config c = profile(name);
        EXPECT_EQ(c.server.listen, "127.0.0.1") << name << ": nothing exposed unasked";
        EXPECT_EQ(c.auth.mode, "none") << name;
        EXPECT_GE(c.resources.nice, 0U) << name;
        EXPECT_TRUE(c.resources.scheduler == SchedulerPolicy::kOther ||
                    c.resources.scheduler == SchedulerPolicy::kBatch ||
                    c.resources.scheduler == SchedulerPolicy::kIdle)
            << name;
        EXPECT_TRUE(c.resources.cpu_affinity.empty())
            << name << ": which cores are the web side's depends on the board";
        EXPECT_LE(c.telemetry.max_websockets, c.server.max_connections) << name;
        EXPECT_LE(c.server.threads, c.server.max_connections) << name;
        EXPECT_EQ(c.bridge.region, "/webhmi") << name;
    }
}

// The golden files are the profiles as they are, in the repository: a figure that
// changes shows in a diff of tests/golden/config/, not only in a C++ file.
TEST(ConfigProfiles, TheResolvedProfilesAreTheGoldenFiles) {
    for (const std::string& name : profile_names()) {
        std::string why;
        EXPECT_TRUE(
            matches_golden("config/profile_" + name + ".json", to_json(profile(name)), &why))
            << why;
    }
}

TEST(ConfigProfiles, AnOverrideLaidOverAProfileIsAlsoAGoldenFile) {
    const LoadResult r = load_config(R"({
        "profile": "minimal",
        "server": { "listen": "127.0.0.2", "port": 9090, "allowed_hosts": ["hmi.example"],
                     "trust_forwarded_for": true },
        "resources": { "cpu_affinity": [2, 3] },
        "frontend": { "static_dir": "/usr/share/webhmi/web" }
    })");
    ASSERT_TRUE(r.ok()) << format(r.problems.front());
    std::string why;
    EXPECT_TRUE(matches_golden("config/minimal_with_overrides.json", to_json(r.config), &why))
        << why;
}
