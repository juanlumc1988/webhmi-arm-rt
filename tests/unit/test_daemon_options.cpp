// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/daemon/options.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "temp_tree.h"
#include "webhmi/config/config.h"

using namespace webhmi::daemon;  // NOLINT(google-build-using-namespace)
namespace config = webhmi::config;
using webhmi::testing_support::TempTree;

namespace {

ParseResult parse(const std::vector<std::string>& args, DaemonOptions* out, std::string* error) {
    std::vector<const char*> argv = {"webhmid"};
    for (const std::string& a : args) {
        argv.push_back(a.c_str());
    }
    return parse_options(static_cast<int>(argv.size()), argv.data(), out, error);
}

std::string bad(const std::vector<std::string>& args) {
    DaemonOptions o;
    std::string error;
    EXPECT_EQ(parse(args, &o, &error), ParseResult::kBad) << (args.empty() ? "" : args[0]);
    return error;
}

}  // namespace

TEST(DaemonOptions, WithNoArgumentsNothingIsGiven) {
    DaemonOptions o;
    std::string error;
    ASSERT_EQ(parse({}, &o, &error), ParseResult::kRun) << error;
    EXPECT_TRUE(o.config_file.empty());
    EXPECT_TRUE(o.profile.empty());
    EXPECT_FALSE(o.listen.has_value());
    EXPECT_FALSE(o.port.has_value());
    EXPECT_FALSE(o.threads.has_value());
    EXPECT_FALSE(o.region.has_value());
    EXPECT_FALSE(o.stale_after_ms.has_value());
    EXPECT_FALSE(o.static_dir.has_value());
    EXPECT_FALSE(o.auth.has_value());
    EXPECT_FALSE(o.print_config);
}

TEST(DaemonOptions, EveryOptionTakesItsValue) {
    DaemonOptions o;
    std::string error;
    ASSERT_EQ(
        parse({"--config", "/etc/webhmi/webhmid.json", "--profile", "minimal", "--listen",
               "0.0.0.0", "--port", "9000", "--threads", "4", "--region", "/rt-side", "--stale-ms",
               "250", "--static-dir", "/srv/web", "--auth", "none", "--print-config"},
              &o, &error),
        ParseResult::kRun)
        << error;
    EXPECT_EQ(o.config_file, "/etc/webhmi/webhmid.json");
    EXPECT_EQ(o.profile, "minimal");
    EXPECT_EQ(o.listen, "0.0.0.0");
    EXPECT_EQ(o.port, 9000);
    EXPECT_EQ(o.threads, 4U);
    EXPECT_EQ(o.region, "/rt-side");
    EXPECT_EQ(o.stale_after_ms, 250U);
    EXPECT_EQ(o.static_dir, "/srv/web");
    EXPECT_EQ(o.auth, "none");
    EXPECT_TRUE(o.print_config);
}

TEST(DaemonOptions, ARepeatedOptionTakesTheLastValueAndTheOrderDoesNotMatter) {
    DaemonOptions a;
    DaemonOptions b;
    std::string error;
    ASSERT_EQ(parse({"--port", "1", "--port", "2", "--threads", "3"}, &a, &error),
              ParseResult::kRun);
    ASSERT_EQ(parse({"--threads", "3", "--port", "1", "--port", "2"}, &b, &error),
              ParseResult::kRun);
    EXPECT_EQ(a.port, 2);
    EXPECT_EQ(b.port, 2);
    EXPECT_EQ(a.threads, b.threads);

    DaemonOptions c;
    ASSERT_EQ(parse({"--listen", "10.0.0.1", "--region", "/a", "--listen", "10.0.0.2", "--region",
                     "/b", "--profile", "shared", "--profile", "minimal"},
                    &c, &error),
              ParseResult::kRun);
    EXPECT_EQ(c.listen, "10.0.0.2");
    EXPECT_EQ(c.region, "/b");
    EXPECT_EQ(c.profile, "minimal");
}

TEST(DaemonOptions, ThePortRangeIsExact) {
    DaemonOptions o;
    std::string error;
    ASSERT_EQ(parse({"--port", "0"}, &o, &error), ParseResult::kRun);
    EXPECT_EQ(o.port, 0) << "0 means any free port: given, and not the same as not given";
    ASSERT_EQ(parse({"--port", "65535"}, &o, &error), ParseResult::kRun);
    EXPECT_EQ(o.port, 65535);
    for (const char* value : {"65536", "70000", "-1", "+1", "1.5", "abc", "", " 80", "80 ", "0x50",
                              "99999999999999999999"}) {
        EXPECT_NE(bad({"--port", value}).find("--port"), std::string::npos) << "'" << value << "'";
    }
}

TEST(DaemonOptions, ThreadsAndStaleAreBounded) {
    DaemonOptions o;
    std::string error;
    ASSERT_EQ(parse({"--threads", "1"}, &o, &error), ParseResult::kRun);
    ASSERT_EQ(parse({"--threads", "64"}, &o, &error), ParseResult::kRun);
    for (const char* value : {"0", "65", "-2", "many"}) {
        EXPECT_NE(bad({"--threads", value}).find("--threads"), std::string::npos) << value;
    }
    ASSERT_EQ(parse({"--stale-ms", "1"}, &o, &error), ParseResult::kRun);
    ASSERT_EQ(parse({"--stale-ms", "86400000"}, &o, &error), ParseResult::kRun);
    for (const char* value : {"0", "86400001", "-1", "soon"}) {
        EXPECT_NE(bad({"--stale-ms", value}).find("--stale-ms"), std::string::npos) << value;
    }
}

TEST(DaemonOptions, AnUnknownOptionOrAMissingValueNamesTheOption) {
    EXPECT_NE(bad({"--no-such-option"}).find("--no-such-option"), std::string::npos);
    EXPECT_NE(bad({"--port"}).find("--port"), std::string::npos) << "the value is missing";
    EXPECT_NE(bad({"--config"}).find("needs a value"), std::string::npos);
    EXPECT_NE(bad({"--static-dir"}).find("needs a value"), std::string::npos);
    EXPECT_NE(bad({"--listen", "127.0.0.1", "--region"}).find("--region"), std::string::npos);
    EXPECT_NE(bad({"positional"}).find("positional"), std::string::npos);
    EXPECT_NE(bad({"--port=8080"}).find("--port=8080"), std::string::npos)
        << "values are the next argument, not after an '='";
    EXPECT_NE(bad({"--print-config=yes"}).find("--print-config=yes"), std::string::npos)
        << "that option takes no value";
}

TEST(DaemonOptions, AnEmptyListenAddressIsRefused) {
    EXPECT_NE(bad({"--listen", ""}).find("--listen"), std::string::npos);
}

TEST(DaemonOptions, HelpAndVersionWinWhereverTheyAre) {
    DaemonOptions o;
    std::string error;
    EXPECT_EQ(parse({"--help"}, &o, &error), ParseResult::kHelp);
    EXPECT_EQ(parse({"--port", "9000", "--help"}, &o, &error), ParseResult::kHelp);
    EXPECT_EQ(parse({"--version"}, &o, &error), ParseResult::kVersion);
    EXPECT_EQ(parse({"--threads", "4", "--version", "--nonsense"}, &o, &error),
              ParseResult::kVersion);
}

TEST(DaemonOptions, ABadCommandLineLeavesTheResultUntouched) {
    DaemonOptions o;
    o.port = 1234;
    std::string error;
    ASSERT_EQ(parse({"--port", "9000", "--threads", "zero"}, &o, &error), ParseResult::kBad);
    EXPECT_EQ(o.port, 1234) << "nothing is half applied";
}

TEST(DaemonOptions, TheUsageNamesEveryOptionTheParserTakes) {
    const std::string usage = usage_text();
    for (const char* option :
         {"--config", "--profile", "--print-config", "--listen", "--port", "--threads", "--region",
          "--stale-ms", "--static-dir", "--auth", "--version", "--help"}) {
        EXPECT_NE(usage.find(option), std::string::npos) << option << " is undocumented";
    }
    EXPECT_NE(usage.find("SIGTERM"), std::string::npos);
}

// ---- what the options make of the configuration -----------------------------------------------

namespace {

DaemonOptions given(const std::vector<std::string>& args) {
    DaemonOptions o;
    std::string error;
    EXPECT_EQ(parse(args, &o, &error), ParseResult::kRun) << error;
    return o;
}

config::Config resolved(const DaemonOptions& options) {
    config::Config c;
    std::string error;
    EXPECT_TRUE(resolve_configuration(options, &c, &error)) << error;
    return c;
}

}  // namespace

TEST(ResolveConfiguration, WithNothingGivenItIsTheDefaultProfile) {
    const config::Config c = resolved(DaemonOptions());
    EXPECT_EQ(config::to_json(c), config::to_json(config::load_profile("shared").config));
}

TEST(ResolveConfiguration, TheProfileOptionNamesTheProfile) {
    for (const char* name : {"dedicated", "shared", "minimal"}) {
        EXPECT_EQ(resolved(given({"--profile", name})).profile, name);
    }
}

TEST(ResolveConfiguration, AFileIsLaidOverTheProfileAndTheOptionWinsOverTheFilesOwnProfile) {
    const TempTree tree;
    tree.write_site("webhmid.json", R"({"profile":"dedicated","server":{"port":9100}})");
    const std::string file = (tree.site() / "webhmid.json").string();

    const config::Config from_file = resolved(given({"--config", file}));
    EXPECT_EQ(from_file.profile, "dedicated");
    EXPECT_EQ(from_file.server.port, 9100);
    EXPECT_EQ(from_file.server.threads, 4U) << "dedicated's";

    const config::Config over = resolved(given({"--config", file, "--profile", "minimal"}));
    EXPECT_EQ(over.profile, "minimal") << "the command line names the profile, not the file";
    EXPECT_EQ(over.server.port, 9100) << "and the file's values still lie over it";
    EXPECT_EQ(over.server.threads, 1U) << "minimal's";
}

TEST(ResolveConfiguration, EachOverrideChangesOneSettingAndOnlyThat) {
    const config::Config base = config::load_profile("shared").config;
    const config::Config c    = resolved(
        given({"--listen", "127.0.0.9", "--port", "0", "--threads", "3", "--region", "/other",
                  "--stale-ms", "250", "--static-dir", "/srv/web", "--auth", "none"}));
    EXPECT_EQ(c.server.listen, "127.0.0.9");
    EXPECT_EQ(c.server.port, 0) << "a port of 0 is an override and not an absent one";
    EXPECT_EQ(c.server.threads, 3U);
    EXPECT_EQ(c.bridge.region, "/other");
    EXPECT_EQ(c.bridge.stale_after_ms, 250U);
    EXPECT_EQ(c.frontend.static_dir, "/srv/web");
    // What was not overridden is the profile's.
    EXPECT_EQ(c.server.max_connections, base.server.max_connections);
    EXPECT_EQ(c.resources.nice, base.resources.nice);
    EXPECT_EQ(c.telemetry.rate_hz, base.telemetry.rate_hz);
}

TEST(ResolveConfiguration, AnOverrideThatContradictsWhatItLiesOverIsRefusedAsAWhole) {
    // 5 threads against the shared profile's 16 connections is fine; against minimal's 4 it is not.
    DaemonOptions o = given({"--profile", "minimal", "--threads", "5"});
    config::Config c;
    std::string error;
    EXPECT_FALSE(resolve_configuration(o, &c, &error));
    EXPECT_NE(error.find("server.threads"), std::string::npos) << error;
    EXPECT_NE(error.find("max_connections (4)"), std::string::npos) << error;

    o = given({"--region", "no-slash"});
    EXPECT_FALSE(resolve_configuration(o, &c, &error));
    EXPECT_NE(error.find("bridge.region"), std::string::npos) << error;
}

TEST(ResolveConfiguration, ABadProfileOrFileSaysSoWithEveryProblemAndTheFileName) {
    config::Config c;
    std::string error;
    EXPECT_FALSE(resolve_configuration(given({"--profile", "nope"}), &c, &error));
    EXPECT_NE(error.find("dedicated, minimal, shared"), std::string::npos) << error;

    EXPECT_FALSE(
        resolve_configuration(given({"--config", "/nonexistent/webhmid.json"}), &c, &error));
    EXPECT_NE(error.find("/nonexistent/webhmid.json"), std::string::npos) << error;

    const TempTree tree;
    tree.write_site("bad.json", R"({"server":{"threads":0,"port":"80","bogus":1}})");
    const std::string file = (tree.site() / "bad.json").string();
    EXPECT_FALSE(resolve_configuration(given({"--config", file}), &c, &error));
    EXPECT_NE(error.find(file), std::string::npos) << "the message names the file: " << error;
    EXPECT_NE(error.find("server.bogus"), std::string::npos) << error;
    EXPECT_NE(error.find("server.port"), std::string::npos) << "every problem at once: " << error;
}

TEST(ResolveConfiguration, AFileThatIsTooBigIsRefusedWithoutReadingAllOfIt) {
    const TempTree tree;
    tree.write_site("big.json", std::string(config::kMaxConfigBytes * 2, ' '));
    config::Config c;
    std::string error;
    EXPECT_FALSE(resolve_configuration(given({"--config", (tree.site() / "big.json").string()}), &c,
                                       &error));
    EXPECT_NE(error.find("more than the limit"), std::string::npos) << error;
}

TEST(ResolveConfiguration, AFailureLeavesTheResultAlone) {
    config::Config c = config::load_profile("dedicated").config;
    std::string error;
    EXPECT_FALSE(resolve_configuration(given({"--profile", "nope"}), &c, &error));
    EXPECT_EQ(c.profile, "dedicated");
}
