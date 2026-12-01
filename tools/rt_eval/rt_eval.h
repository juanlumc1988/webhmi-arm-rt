// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The evaluator of the RT validation (E7.1, docs/roadmap.md section 7.4): it reads what
// cyclictest wrote (--json, with --histogram when percentiles are wanted) and decides whether the
// real-time side kept its deadline with the web side running, against the run without it:
//
//   1. the worst latency with the web side up is not above the deadline, and
//   2. it grew, against the run without it, by no more than the agreed threshold.
//
// It decides and reports; it does not run anything. The scripts of tests/rt run cyclictest, and
// this says whether the result is acceptable, in a way that can be tested: a validation whose
// verdict is a person reading numbers is a validation that varies with the person.
//
// The numbers are microseconds, as cyclictest's are.

#ifndef WEBHMI_TOOLS_RT_EVAL_RT_EVAL_H
#define WEBHMI_TOOLS_RT_EVAL_RT_EVAL_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace webhmi {
namespace rt_eval {

// What one cyclictest thread measured.
struct ThreadResult {
    int index            = 0;
    std::uint64_t cycles = 0;
    std::uint64_t min_us = 0;
    double avg_us        = 0.0;
    std::uint64_t max_us = 0;
    int cpu              = -1;
    // Latency in microseconds -> how many cycles had it. Only with --histogram, and only up to
    // the size asked for: what was slower is counted in `cycles` and nowhere here.
    std::map<std::uint64_t, std::uint64_t> histogram;
};

struct RunResult {
    std::vector<ThreadResult> threads;
};

// Reads cyclictest's JSON. False, with the reason, if it is not that, or a number in it is not
// what a measurement can be.
bool parse_cyclictest(const std::string& json_text, RunResult* out, std::string* error);

// The latency under which `fraction` of the cycles of the thread fell (0.999 for p99.9), read
// from the histogram. A cycle that was slower than the histogram reaches is not in it, so when the
// rank falls there the answer is the thread's maximum, which is never below the truth. Nothing
// without a histogram, or with no cycles.
std::optional<std::uint64_t> percentile(const ThreadResult& thread, double fraction);

// A whole run in a few figures, the worst of its threads: it is the worst that a deadline is about.
struct Summary {
    std::size_t threads  = 0;
    std::uint64_t cycles = 0;             // of all threads
    std::uint64_t max_us = 0;             // the worst cycle of any thread
    double avg_us        = 0.0;           // of all cycles
    std::optional<std::uint64_t> p99_us;  // the worst thread's, if there are histograms
    std::optional<std::uint64_t> p999_us;
};

Summary summarize(const RunResult& run);

struct Thresholds {
    std::optional<std::uint64_t> deadline_us;   // the worst latency may not exceed it
    std::optional<std::uint64_t> max_delta_us;  // nor grow by more than this over the baseline
    std::optional<std::uint64_t> max_p999_us;   // nor the 99.9th percentile exceed it
    std::uint64_t min_cycles = 1000;            // a run shorter than this proves nothing
};

struct Check {
    std::string name;  // "deadline", "growth", "p99.9", "cycles", "baseline"
    bool passed = false;
    std::string detail;  // "max 1743 us <= deadline 2000 us"
};

struct Verdict {
    bool passed = false;  // every check passed, and there was at least one
    std::vector<Check> checks;
};

// Judges `loaded` (the web side up) against the thresholds and, if there is one, against
// `baseline` (the same without it). A threshold that was not given is not checked, but a
// run that has no data to judge, or a growth that is asked for with no baseline, fails: nothing
// passes by not being looked at.
Verdict evaluate(const Summary& loaded, const Summary* baseline, const Thresholds& thresholds);

// The same, as text for a person and as JSON for whatever reads it next.
std::string report(const Summary& loaded, const Summary* baseline, const Verdict& verdict);
std::string report_json(const Summary& loaded, const Summary* baseline,
                        const Thresholds& thresholds, const Verdict& verdict);

}  // namespace rt_eval
}  // namespace webhmi

#endif  // WEBHMI_TOOLS_RT_EVAL_RT_EVAL_H
