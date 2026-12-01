// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The evaluator of the RT validation (E7.1). A verdict that decides whether a real-time deadline
// was kept has to be right at its edges: what is exactly at the limit, what is missing, what is
// malformed. The inputs are real cyclictest outputs (tests/golden/cyclictest) and ones made to
// have the shape each case needs.

#include "rt_eval/rt_eval.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <ios>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "child_process.h"

using nlohmann::json;
using namespace webhmi::rt_eval;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::ChildProcess;
using webhmi::testing_support::command_for;

namespace {

std::string golden(const std::string& name) {
    const std::ifstream in(std::string(WEBHMI_SOURCE_DIR) + "/tests/golden/cyclictest/" + name,
                           std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// The JSON of a one-thread run with the figures given.
std::string run_json(std::uint64_t cycles, std::uint64_t min, double avg, std::uint64_t max,
                     const std::map<std::uint64_t, std::uint64_t>& histogram = {}) {
    json thread = {{"cycles", cycles}, {"min", min}, {"avg", avg},
                   {"max", max},       {"cpu", 2},   {"node", 0}};
    if (!histogram.empty()) {
        json bins = json::object();
        for (const auto& bin : histogram) {
            bins[std::to_string(bin.first)] = bin.second;
        }
        thread["histogram"] = bins;
    }
    const json document = {{"num_threads", 1}, {"thread", {{"0", thread}}}};
    return document.dump();
}

Summary summary_of(const std::string& text) {
    RunResult run;
    std::string error;
    EXPECT_TRUE(parse_cyclictest(text, &run, &error)) << error;
    return summarize(run);
}

Summary plain(std::uint64_t cycles, std::uint64_t max) {
    Summary s;
    s.threads = 1;
    s.cycles  = cycles;
    s.max_us  = max;
    s.avg_us  = 50.0;
    return s;
}

const Check* find(const Verdict& v, const std::string& name) {
    for (const Check& c : v.checks) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

}  // namespace

// ---- reading what cyclictest wrote ---------------------------------------------------------

TEST(RtEvalParse, ARealRunWithAHistogramIsRead) {
    RunResult run;
    std::string error;
    ASSERT_TRUE(parse_cyclictest(golden("two-threads-histogram.json"), &run, &error)) << error;
    ASSERT_EQ(run.threads.size(), 2U);
    EXPECT_EQ(run.threads[0].cycles, 3000U);
    EXPECT_EQ(run.threads[0].max_us, 17077U);
    EXPECT_EQ(run.threads[1].max_us, 23346U);
    EXPECT_FALSE(run.threads[0].histogram.empty());
    EXPECT_EQ(run.threads[0].histogram.begin()->first, 15U) << "the fastest cycle of the file";
}

TEST(RtEvalParse, ARealRunWithoutOneIsReadToo) {
    RunResult run;
    std::string error;
    ASSERT_TRUE(parse_cyclictest(golden("one-thread-no-histogram.json"), &run, &error)) << error;
    ASSERT_EQ(run.threads.size(), 1U);
    EXPECT_EQ(run.threads[0].cycles, 2000U);
    EXPECT_TRUE(run.threads[0].histogram.empty());
    EXPECT_EQ(run.threads[0].max_us, 11064U);
}

TEST(RtEvalParse, WhatIsNotWhatCyclictestWritesIsRefusedWithAReason) {
    const struct {
        const char* label;
        std::string text;
        const char* says;
    } cases[] = {
        {"not json", "latency was fine", "not a JSON object"},
        {"an array", "[1,2]", "not a JSON object"},
        {"empty", "", "not a JSON object"},
        {"no threads", R"({"thread": {}})", "at least one thread"},
        {"no thread key", R"({"num_threads": 1})", "at least one thread"},
        {"thread not numbered", R"({"thread": {"a": {"cycles":1,"min":1,"avg":1.0,"max":1}}})",
         "not numbered"},
        {"negative max", R"({"thread": {"0": {"cycles":10,"min":1,"avg":1.0,"max":-5}}})",
         "not negative"},
        {"cycles as text", R"({"thread": {"0": {"cycles":"10","min":1,"avg":1.0,"max":5}}})",
         "whole numbers"},
        {"no avg", R"({"thread": {"0": {"cycles":10,"min":1,"max":5}}})", "avg"},
        {"min above max", R"({"thread": {"0": {"cycles":10,"min":9,"avg":9.0,"max":5}}})",
         "min is above max"},
        {"avg above max", R"({"thread": {"0": {"cycles":10,"min":1,"avg":90.0,"max":5}}})",
         "avg is above max"},
        {"histogram that counts too much",
         R"({"thread": {"0": {"cycles":10,"min":1,"avg":2.0,"max":5,"histogram":{"1":8,"2":8}}}})",
         "counts 16 cycles but only 10 ran"},
        {"histogram above the max",
         R"({"thread": {"0": {"cycles":10,"min":1,"avg":2.0,"max":5,"histogram":{"9":1}}}})",
         "above the maximum"},
        {"histogram bin not a number",
         R"({"thread": {"0": {"cycles":10,"min":1,"avg":2.0,"max":5,"histogram":{"x":1}}}})",
         "not a count"},
        {"histogram that is not an object",
         R"({"thread": {"0": {"cycles":10,"min":1,"avg":2.0,"max":5,"histogram":[1]}}})",
         "histogram is not an object"},
    };
    for (const auto& c : cases) {
        RunResult run;
        std::string error;
        EXPECT_FALSE(parse_cyclictest(c.text, &run, &error)) << c.label;
        EXPECT_NE(error.find(c.says), std::string::npos) << c.label << ": " << error;
    }
}

TEST(RtEvalParse, ARunWithNoCyclesIsReadAndJudgedLater) {
    RunResult run;
    std::string error;
    EXPECT_TRUE(parse_cyclictest(R"({"thread": {"0": {"cycles":0,"min":0,"avg":0.0,"max":0}}})",
                                 &run, &error))
        << error;
}

// ---- percentiles -----------------------------------------------------------------------------

TEST(RtEvalPercentile, IsTheLatencyUnderWhichThatShareOfTheCyclesFell) {
    ThreadResult t;
    t.cycles    = 1000;
    t.max_us    = 40;
    t.histogram = {{10, 900}, {20, 90}, {30, 9}, {40, 1}};
    EXPECT_EQ(percentile(t, 0.50), 10U);
    EXPECT_EQ(percentile(t, 0.90), 10U) << "the 900th cycle is the last of the first bin";
    EXPECT_EQ(percentile(t, 0.901), 20U) << "and the 901st is the first of the next";
    EXPECT_EQ(percentile(t, 0.99), 20U);
    EXPECT_EQ(percentile(t, 0.999), 30U);
    EXPECT_EQ(percentile(t, 1.0), 40U);
}

// 95% of ten cycles is nine and a half: the cycle that makes it 95% is the tenth, and the answer
// that hides it (nine, rounded down) is a percentile that flatters.
TEST(RtEvalPercentile, TheRankIsRoundedUpSoThatItNeverFlattersTheRun) {
    ThreadResult t;
    t.cycles    = 10;
    t.max_us    = 100;
    t.histogram = {{1, 9}, {100, 1}};
    EXPECT_EQ(percentile(t, 0.95), 100U);
    EXPECT_EQ(percentile(t, 0.90), 1U) << "nine of ten is exactly 90%";
    t.cycles    = 1001;
    t.histogram = {{5, 990}, {50, 11}};
    EXPECT_EQ(percentile(t, 0.99), 50U) << "the 991st cycle of 1001 (990.99 rounded up)";
}

TEST(RtEvalPercentile, ACycleSlowerThanTheHistogramReachesIsNeverUnderestimated) {
    ThreadResult t;
    t.cycles    = 1000;
    t.max_us    = 500;  // five cycles were slower than the histogram goes
    t.histogram = {{10, 995}};
    EXPECT_EQ(percentile(t, 0.99), 10U) << "the 990th is still in the histogram";
    EXPECT_EQ(percentile(t, 0.999), 500U)
        << "the 999th is not: it is at most the maximum, and is reported as it";
}

TEST(RtEvalPercentile, NeedsAHistogramAndCyclesAndASensibleFraction) {
    ThreadResult none;
    none.cycles = 10;
    EXPECT_FALSE(percentile(none, 0.99).has_value());
    ThreadResult empty;
    empty.histogram = {{1, 1}};
    EXPECT_FALSE(percentile(empty, 0.99).has_value()) << "no cycles";
    ThreadResult t;
    t.cycles    = 10;
    t.max_us    = 5;
    t.histogram = {{5, 10}};
    EXPECT_FALSE(percentile(t, 0.0).has_value());
    EXPECT_FALSE(percentile(t, -1.0).has_value());
    EXPECT_FALSE(percentile(t, 1.5).has_value());
}

// ---- a run in a few figures --------------------------------------------------------------------

TEST(RtEvalSummary, IsTheWorstOfTheThreadsAndTheAverageOfAllTheCycles) {
    const Summary s = summary_of(golden("two-threads-histogram.json"));
    EXPECT_EQ(s.threads, 2U);
    EXPECT_EQ(s.cycles, 6000U);
    EXPECT_EQ(s.max_us, 23346U) << "the worst cycle of any thread: what a deadline is about";
    EXPECT_NEAR(s.avg_us, (62.14 + 64.98) / 2.0, 0.01) << "weighted by cycles";
    ASSERT_TRUE(s.p99_us.has_value());
    ASSERT_TRUE(s.p999_us.has_value());
    EXPECT_LE(s.p99_us.value_or(0), s.p999_us.value_or(0));
    EXPECT_LE(s.p999_us.value_or(0), s.max_us);
}

TEST(RtEvalSummary, HasNoPercentilesWithoutAHistogramInEveryThread) {
    const Summary s = summary_of(golden("one-thread-no-histogram.json"));
    EXPECT_FALSE(s.p99_us.has_value());
    EXPECT_FALSE(s.p999_us.has_value());

    // One thread with one and one without: nothing is said of what is not known of both.
    const std::string mixed =
        R"({"thread": {"0": {"cycles":10,"min":1,"avg":2.0,"max":5,"histogram":{"2":10}},)"
        R"("1": {"cycles":10,"min":1,"avg":2.0,"max":5}}})";
    const Summary m = summary_of(mixed);
    EXPECT_FALSE(m.p99_us.has_value());
}

// From the file to the verdict: a run in which five cycles in a thousand were slower than the
// histogram goes has a 99.9th percentile that is its maximum, and a limit under that fails.
TEST(RtEvalSummary, ASlowTailBeyondTheHistogramIsWhatThePercentileIsHeldTo) {
    const Summary s = summary_of(run_json(1000, 5, 12.0, 500, {{10, 995}}));
    ASSERT_TRUE(s.p99_us.has_value());
    ASSERT_TRUE(s.p999_us.has_value());
    EXPECT_EQ(s.p99_us.value_or(0), 10U);
    EXPECT_EQ(s.p999_us.value_or(0), 500U);
    Thresholds t;
    t.max_p999_us   = 200;
    const Verdict v = evaluate(s, nullptr, t);
    EXPECT_FALSE(v.passed);
    EXPECT_NE(find(v, "p99.9")->detail.find("500 us > the limit of 200 us"), std::string::npos)
        << find(v, "p99.9")->detail;
}

TEST(RtEvalSummary, TheWeightOfAThreadIsItsCycles) {
    const std::string text = R"({"thread": {"0": {"cycles":100,"min":1,"avg":10.0,"max":50},)"
                             R"("1": {"cycles":300,"min":1,"avg":30.0,"max":40}}})";
    const Summary s        = summary_of(text);
    EXPECT_NEAR(s.avg_us, (100 * 10.0 + 300 * 30.0) / 400.0, 1e-9);
    EXPECT_EQ(s.max_us, 50U);
}

// ---- the verdict, at its edges
// ---------------------------------------------------------------------

TEST(RtEvalVerdict, TheDeadlineIsKeptAtExactlyTheDeadlineAndBrokenOneMicrosecondAfter) {
    Thresholds t;
    t.deadline_us = 1000;
    EXPECT_TRUE(evaluate(plain(5000, 1000), nullptr, t).passed);
    const Verdict over = evaluate(plain(5000, 1001), nullptr, t);
    EXPECT_FALSE(over.passed);
    ASSERT_NE(find(over, "deadline"), nullptr);
    EXPECT_FALSE(find(over, "deadline")->passed);
    EXPECT_NE(find(over, "deadline")->detail.find("1001 us > the deadline of 1000 us"),
              std::string::npos)
        << find(over, "deadline")->detail;
}

TEST(RtEvalVerdict, TheGrowthIsJudgedAgainstTheBaselineAtItsEdgeToo) {
    Thresholds t;
    t.max_delta_us     = 100;
    const Summary base = plain(5000, 400);
    EXPECT_TRUE(evaluate(plain(5000, 500), &base, t).passed) << "grew by exactly the limit";
    EXPECT_FALSE(evaluate(plain(5000, 501), &base, t).passed) << "one more";
    EXPECT_TRUE(evaluate(plain(5000, 300), &base, t).passed)
        << "faster than the baseline is not growth";
    EXPECT_TRUE(evaluate(plain(5000, 400), &base, t).passed);
}

TEST(RtEvalVerdict, ALimitOnTheGrowthWithNoBaselineFailsInsteadOfPassing) {
    Thresholds t;
    t.max_delta_us  = 100;
    const Verdict v = evaluate(plain(5000, 10), nullptr, t);
    EXPECT_FALSE(v.passed);
    ASSERT_NE(find(v, "growth"), nullptr);
    EXPECT_NE(find(v, "growth")->detail.find("no run without"), std::string::npos);
}

TEST(RtEvalVerdict, TheDeadlineAndTheGrowthAreBothNeededWhenBothAreAsked) {
    Thresholds t;
    t.deadline_us      = 1000;
    t.max_delta_us     = 100;
    const Summary base = plain(5000, 800);
    EXPECT_TRUE(evaluate(plain(5000, 900), &base, t).passed);
    EXPECT_FALSE(evaluate(plain(5000, 1100), &base, t).passed) << "over the deadline";
    EXPECT_FALSE(evaluate(plain(5000, 950), &base, t).passed) << "within the deadline, grew by 150";
    const Verdict v = evaluate(plain(5000, 1100), &base, t);
    EXPECT_FALSE(find(v, "deadline")->passed);
    EXPECT_FALSE(find(v, "growth")->passed) << "all the checks are reported, not only the first";
}

TEST(RtEvalVerdict, ThePercentileNeedsAHistogramAndIsHeldToItsLimit) {
    Thresholds t;
    t.max_p999_us = 200;
    Summary s     = plain(5000, 900);
    EXPECT_FALSE(evaluate(s, nullptr, t).passed)
        << "no histogram: it cannot be judged, so it fails";
    s.p999_us = 200;
    EXPECT_TRUE(evaluate(s, nullptr, t).passed);
    s.p999_us = 201;
    EXPECT_FALSE(evaluate(s, nullptr, t).passed);
}

TEST(RtEvalVerdict, ARunTooShortToProveAnythingFailsWhateverItMeasured) {
    Thresholds t;
    t.deadline_us = 1000;
    t.min_cycles  = 1000;
    EXPECT_FALSE(evaluate(plain(999, 10), nullptr, t).passed);
    EXPECT_TRUE(evaluate(plain(1000, 10), nullptr, t).passed);
    const Summary short_base = plain(10, 10);
    Thresholds with_growth   = t;
    with_growth.max_delta_us = 100;
    EXPECT_FALSE(evaluate(plain(5000, 10), &short_base, with_growth).passed)
        << "nor can a short baseline";
}

TEST(RtEvalVerdict, WithNoLimitAtAllNothingWasJudgedAndItDoesNotPass) {
    const Verdict v = evaluate(plain(5000, 10), nullptr, Thresholds());
    EXPECT_FALSE(v.passed);
    ASSERT_NE(find(v, "thresholds"), nullptr);
}

TEST(RtEvalVerdict, ARunWithNoCyclesCannotKeepADeadline) {
    Thresholds t;
    t.deadline_us = 1000;
    t.min_cycles  = 0;
    EXPECT_FALSE(evaluate(plain(0, 0), nullptr, t).passed)
        << "a maximum of 0 over no cycles is no measurement";
}

// ---- what is written
// ------------------------------------------------------------------------------

TEST(RtEvalReport, SaysTheFiguresTheChecksAndTheVerdictForAPerson) {
    Thresholds t;
    t.deadline_us          = 2000;
    t.max_delta_us         = 500;
    const Summary base     = plain(6000, 380);
    const Summary load     = plain(6000, 1743);
    const Verdict v        = evaluate(load, &base, t);
    const std::string text = report(load, &base, v);
    EXPECT_NE(text.find("1743"), std::string::npos) << text;
    EXPECT_NE(text.find("+1363"), std::string::npos) << "the growth: " << text;
    EXPECT_NE(text.find("PASS  deadline"), std::string::npos) << text;
    EXPECT_NE(text.find("FAIL  growth"), std::string::npos) << text;
    EXPECT_NE(text.find("verdict: FAIL"), std::string::npos) << text;
}

TEST(RtEvalReport, IsTheSameThingAsJsonForWhateverReadsItNext) {
    Thresholds t;
    t.deadline_us      = 2000;
    const Summary load = plain(6000, 1743);
    const Verdict v    = evaluate(load, nullptr, t);
    const json j       = json::parse(report_json(load, nullptr, t, v));
    EXPECT_TRUE(j["passed"].get<bool>());
    EXPECT_EQ(j["loaded"]["max_us"], 1743);
    EXPECT_TRUE(j["baseline"].is_null());
    EXPECT_EQ(j["thresholds"]["deadline_us"], 2000);
    EXPECT_TRUE(j["thresholds"]["max_delta_us"].is_null());
    ASSERT_TRUE(j["checks"].is_array());
    EXPECT_EQ(j["checks"][0]["name"], "cycles");
}

// ---- the command
// ----------------------------------------------------------------------------------------

namespace {

struct Ran {
    int code = -99;
    std::string out;
    std::string err;
};

Ran eval(const std::vector<std::string>& arguments) {
    ChildProcess process;
    Ran ran;
    if (!process.start(command_for(WEBHMI_EMULATOR, WEBHMI_RT_EVAL_PATH, arguments))) {
        return ran;
    }
    process.wait_exit(30000, &ran.code);
    ran.out = process.stdout_text();
    ran.err = process.stderr_text();
    return ran;
}

std::string golden_path(const std::string& name) {
    return std::string(WEBHMI_SOURCE_DIR) + "/tests/golden/cyclictest/" + name;
}

}  // namespace

TEST(RtEvalCommand, ExitsZeroWhenTheDeadlineIsKeptAndSaysSo) {
    const Ran r =
        eval({"--loaded", golden_path("two-threads-histogram.json"), "--deadline-us", "30000"});
    EXPECT_EQ(r.code, 0) << r.out << r.err;
    EXPECT_NE(r.out.find("verdict: PASS"), std::string::npos) << r.out;
}

TEST(RtEvalCommand, ExitsOneWhenItIsNotAndNamesTheCheck) {
    const Ran r =
        eval({"--loaded", golden_path("two-threads-histogram.json"), "--deadline-us", "20000"});
    EXPECT_EQ(r.code, 1) << r.out << r.err;
    EXPECT_NE(r.out.find("FAIL  deadline"), std::string::npos) << r.out;
}

TEST(RtEvalCommand, ComparesWithABaselineAndWritesTheVerdictAsJson) {
    const std::string out = "/tmp/webhmi-rt-eval-" + std::to_string(::getpid()) + ".json";
    const Ran r = eval({"--loaded", golden_path("two-threads-histogram.json"), "--baseline",
                        golden_path("one-thread-no-histogram.json"), "--max-delta-us", "20000",
                        "--min-cycles", "1000", "--json", out});
    // 23346 against 11064 grew by 12282, within 20000.
    EXPECT_EQ(r.code, 0) << r.out << r.err;
    EXPECT_NE(r.out.find("+12282"), std::string::npos) << r.out;
    const std::ifstream in(out);
    std::ostringstream text;
    text << in.rdbuf();
    const json j = json::parse(text.str(), nullptr, false);
    ASSERT_FALSE(j.is_discarded()) << text.str();
    EXPECT_TRUE(j["passed"].get<bool>());
    std::remove(out.c_str());
}

TEST(RtEvalCommand, ExitsTwoForWhatIsWrongWithTheCommandLineOrTheFiles) {
    EXPECT_EQ(eval({}).code, 2) << "no --loaded";
    EXPECT_EQ(eval({"--loaded"}).code, 2) << "an option with no value";
    EXPECT_EQ(eval({"--loaded", "/nonexistent/run.json", "--deadline-us", "1"}).code, 2);
    EXPECT_EQ(
        eval({"--loaded", golden_path("one-thread-no-histogram.json"), "--deadline-us", "ten"})
            .code,
        2);
    EXPECT_EQ(
        eval({"--loaded", golden_path("one-thread-no-histogram.json"), "--deadline-us", "-5"}).code,
        2);
    EXPECT_EQ(
        eval({"--loaded", golden_path("one-thread-no-histogram.json"), "--frobnicate", "1"}).code,
        2);
    const Ran bad = eval(
        {"--loaded", std::string(WEBHMI_SOURCE_DIR) + "/CMakeLists.txt", "--deadline-us", "1"});
    EXPECT_EQ(bad.code, 2);
    EXPECT_NE(bad.err.find("not a JSON object"), std::string::npos) << bad.err;
    EXPECT_EQ(eval({"--help"}).code, 0);
}

TEST(RtEvalCommand, AVerdictWithNoLimitGivenIsNotAPass) {
    const Ran r = eval({"--loaded", golden_path("two-threads-histogram.json")});
    EXPECT_EQ(r.code, 1) << r.out;
    EXPECT_NE(r.out.find("nothing was judged"), std::string::npos) << r.out;
}
