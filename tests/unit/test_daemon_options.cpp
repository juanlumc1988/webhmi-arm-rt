// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/daemon/options.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace webhmi::daemon;  // NOLINT(google-build-using-namespace)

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

TEST(DaemonOptions, WithNoArgumentsTheDefaultsAreTheSafeOnes) {
    DaemonOptions o;
    std::string error;
    ASSERT_EQ(parse({}, &o, &error), ParseResult::kRun) << error;
    EXPECT_EQ(o.listen, "127.0.0.1") << "the loopback: nothing exposed unasked";
    EXPECT_EQ(o.port, 8080);
    EXPECT_EQ(o.threads, 2U);
    EXPECT_EQ(o.region, "/webhmi");
    EXPECT_EQ(o.stale_after_ms, 1000U);
    EXPECT_TRUE(o.static_dir.empty());
    EXPECT_EQ(o.auth, "none");
}

TEST(DaemonOptions, EveryOptionTakesItsValue) {
    DaemonOptions o;
    std::string error;
    ASSERT_EQ(parse({"--listen", "0.0.0.0", "--port", "9000", "--threads", "4", "--region",
                     "/rt-side", "--stale-ms", "250", "--static-dir", "/srv/web", "--auth", "none"},
                    &o, &error),
              ParseResult::kRun)
        << error;
    EXPECT_EQ(o.listen, "0.0.0.0");
    EXPECT_EQ(o.port, 9000);
    EXPECT_EQ(o.threads, 4U);
    EXPECT_EQ(o.region, "/rt-side");
    EXPECT_EQ(o.stale_after_ms, 250U);
    EXPECT_EQ(o.static_dir, "/srv/web");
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
    ASSERT_EQ(
        parse({"--listen", "10.0.0.1", "--region", "/a", "--listen", "10.0.0.2", "--region", "/b"},
              &c, &error),
        ParseResult::kRun);
    EXPECT_EQ(c.listen, "10.0.0.2");
    EXPECT_EQ(c.region, "/b");
}

TEST(DaemonOptions, ThePortRangeIsExact) {
    DaemonOptions o;
    std::string error;
    ASSERT_EQ(parse({"--port", "0"}, &o, &error), ParseResult::kRun);
    EXPECT_EQ(o.port, 0) << "0 means any free port";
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
    EXPECT_NE(bad({"--static-dir"}).find("needs a value"), std::string::npos);
    EXPECT_NE(bad({"--listen", "127.0.0.1", "--region"}).find("--region"), std::string::npos);
    EXPECT_NE(bad({"positional"}).find("positional"), std::string::npos);
    EXPECT_NE(bad({"--port=8080"}).find("--port=8080"), std::string::npos)
        << "values are the next argument, not after an '='";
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
    for (const char* option : {"--listen", "--port", "--threads", "--region", "--stale-ms",
                               "--static-dir", "--auth", "--version", "--help"}) {
        EXPECT_NE(usage.find(option), std::string::npos) << option << " is undocumented";
    }
    EXPECT_NE(usage.find("SIGTERM"), std::string::npos);
}
