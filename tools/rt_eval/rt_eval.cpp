// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "rt_eval/rt_eval.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace webhmi {
namespace rt_eval {

namespace {

using nlohmann::json;

bool unsigned_field(const json& object, const char* key, std::uint64_t* out) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_integer() || it->get<std::int64_t>() < 0) {
        return false;
    }
    *out = it->get<std::uint64_t>();
    return true;
}

// A whole decimal number and nothing else: the key of a histogram bin.
bool parse_bin(const std::string& text, std::uint64_t* out) {
    if (text.empty() || text.size() > 18 ||
        text.find_first_not_of("0123456789") != std::string::npos) {
        return false;
    }
    *out = std::strtoull(text.c_str(), nullptr, 10);
    return true;
}

std::string us(std::uint64_t value) {
    return std::to_string(value) + " us";
}

std::string fixed(double value, int decimals) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
    return buffer;
}

}  // namespace

namespace {

// The histogram of a thread: latency in microseconds -> cycles. The reason it is not one, or "".
std::string parse_histogram(const json& histogram, ThreadResult* r) {
    if (!histogram.is_object()) {
        return "histogram is not an object";
    }
    std::uint64_t counted = 0;
    for (auto bin = histogram.begin(); bin != histogram.end(); ++bin) {
        std::uint64_t latency = 0;
        if (!parse_bin(bin.key(), &latency) || !bin->is_number_integer() ||
            bin->get<std::int64_t>() < 0) {
            return "histogram bin \"" + bin.key() + "\" is not a count";
        }
        if (latency > r->max_us) {
            return "histogram has a latency above the maximum";
        }
        r->histogram[latency] = bin->get<std::uint64_t>();
        counted += bin->get<std::uint64_t>();
    }
    if (counted > r->cycles) {
        return "histogram counts " + std::to_string(counted) + " cycles but only " +
               std::to_string(r->cycles) + " ran";
    }
    return "";
}

// One thread of the result. The reason it is not what a measurement can be, or "".
std::string parse_thread(const json& t, ThreadResult* r) {
    if (!t.is_object()) {
        return "not an object";
    }
    if (!unsigned_field(t, "cycles", &r->cycles) || !unsigned_field(t, "min", &r->min_us) ||
        !unsigned_field(t, "max", &r->max_us)) {
        return "cycles, min and max must be whole numbers, not negative";
    }
    const auto avg = t.find("avg");
    if (avg == t.end() || !avg->is_number() || !std::isfinite(avg->get<double>()) ||
        avg->get<double>() < 0.0) {
        return "avg must be a number, not negative";
    }
    r->avg_us = avg->get<double>();
    if (const auto cpu = t.find("cpu"); cpu != t.end() && cpu->is_number_integer()) {
        r->cpu = cpu->get<int>();
    }
    if (r->cycles > 0 && r->min_us > r->max_us) {
        return "min is above max";
    }
    if (r->cycles > 0 && r->avg_us > static_cast<double>(r->max_us) + 1.0) {
        return "avg is above max";
    }
    if (const auto histogram = t.find("histogram"); histogram != t.end()) {
        return parse_histogram(*histogram, r);
    }
    return "";
}

}  // namespace

bool parse_cyclictest(const std::string& json_text, RunResult* out, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    const json document = json::parse(json_text, nullptr, false);
    if (document.is_discarded() || !document.is_object()) {
        return fail("not a JSON object: this is not what cyclictest --json writes");
    }
    const auto threads = document.find("thread");
    if (threads == document.end() || !threads->is_object() || threads->empty()) {
        return fail("no \"thread\" object with at least one thread in it");
    }

    RunResult run;
    for (auto it = threads->begin(); it != threads->end(); ++it) {
        ThreadResult r;
        std::uint64_t index_value = 0;
        if (!parse_bin(it.key(), &index_value)) {
            return fail("thread \"" + it.key() + "\" is not numbered");
        }
        r.index                  = static_cast<int>(index_value);
        const std::string reason = parse_thread(it.value(), &r);
        if (!reason.empty()) {
            return fail("thread " + it.key() + ": " + reason);
        }
        run.threads.push_back(std::move(r));
    }
    std::sort(run.threads.begin(), run.threads.end(),
              [](const ThreadResult& a, const ThreadResult& b) { return a.index < b.index; });
    *out = std::move(run);
    return true;
}

std::optional<std::uint64_t> percentile(const ThreadResult& thread, double fraction) {
    if (thread.histogram.empty() || thread.cycles == 0 || !(fraction > 0.0) || fraction > 1.0) {
        return std::nullopt;
    }
    // The cycle of this rank (1-based) from the fastest: ceil, so that 99.9% of 1000 cycles is the
    // 999th and not the 1000th.
    const auto rank =
        static_cast<std::uint64_t>(std::ceil(fraction * static_cast<double>(thread.cycles) - 1e-9));
    std::uint64_t seen = 0;
    for (const auto& bin : thread.histogram) {
        seen += bin.second;
        if (seen >= std::max<std::uint64_t>(rank, 1)) {
            return bin.first;
        }
    }
    return thread.max_us;  // in the cycles that were slower than the histogram reaches
}

Summary summarize(const RunResult& run) {
    Summary s;
    s.threads               = run.threads.size();
    double weighted         = 0.0;
    bool all_have_histogram = !run.threads.empty();
    std::uint64_t p99       = 0;
    std::uint64_t p999      = 0;
    for (const ThreadResult& t : run.threads) {
        s.cycles += t.cycles;
        s.max_us = std::max(s.max_us, t.max_us);
        weighted += t.avg_us * static_cast<double>(t.cycles);
        const auto a = percentile(t, 0.99);
        const auto b = percentile(t, 0.999);
        if (a && b) {
            p99  = std::max(p99, *a);
            p999 = std::max(p999, *b);
        } else {
            all_have_histogram = false;
        }
    }
    s.avg_us = s.cycles > 0 ? weighted / static_cast<double>(s.cycles) : 0.0;
    if (all_have_histogram) {
        s.p99_us  = p99;
        s.p999_us = p999;
    }
    return s;
}

Verdict evaluate(const Summary& loaded, const Summary* baseline, const Thresholds& thresholds) {
    Verdict verdict;
    const auto add = [&](const std::string& name, bool passed, const std::string& detail) {
        verdict.checks.push_back({name, passed, detail});
    };

    add("cycles", loaded.cycles >= thresholds.min_cycles,
        std::to_string(loaded.cycles) + " cycles measured with the web side up, at least " +
            std::to_string(thresholds.min_cycles) + " needed");
    if (baseline != nullptr) {
        add("baseline-cycles", baseline->cycles >= thresholds.min_cycles,
            std::to_string(baseline->cycles) + " cycles measured without it, at least " +
                std::to_string(thresholds.min_cycles) + " needed");
    }

    if (thresholds.deadline_us) {
        add("deadline", loaded.cycles > 0 && loaded.max_us <= *thresholds.deadline_us,
            "worst latency " + us(loaded.max_us) +
                (loaded.max_us <= *thresholds.deadline_us ? " <= " : " > ") + "the deadline of " +
                us(*thresholds.deadline_us));
    }
    if (thresholds.max_delta_us) {
        if (baseline == nullptr) {
            add("growth", false,
                "a limit on the growth was given and there is no run without the web side");
        } else {
            const bool grew        = loaded.max_us > baseline->max_us;
            const std::uint64_t by = grew ? loaded.max_us - baseline->max_us : 0;
            add("growth", loaded.cycles > 0 && by <= *thresholds.max_delta_us,
                "worst latency " + (grew ? "grew by " + us(by) : std::string("did not grow")) +
                    " (" + us(baseline->max_us) + " -> " + us(loaded.max_us) + "), the limit is " +
                    us(*thresholds.max_delta_us));
        }
    }
    if (thresholds.max_p999_us) {
        if (!loaded.p999_us) {
            add("p99.9", false,
                "no histogram in the run: cyclictest has to be run with --histogram");
        } else {
            add("p99.9", *loaded.p999_us <= *thresholds.max_p999_us,
                "99.9th percentile " + us(*loaded.p999_us) +
                    (*loaded.p999_us <= *thresholds.max_p999_us ? " <= " : " > ") +
                    "the limit of " + us(*thresholds.max_p999_us));
        }
    }
    if (!thresholds.deadline_us && !thresholds.max_delta_us && !thresholds.max_p999_us) {
        add("thresholds", false,
            "no deadline, growth or percentile limit was given: nothing was judged");
    }

    verdict.passed = std::all_of(verdict.checks.begin(), verdict.checks.end(),
                                 [](const Check& c) { return c.passed; });
    return verdict;
}

namespace {

std::string row(const std::string& label, const std::string& baseline, const std::string& loaded,
                const std::string& delta) {
    char buffer[200];
    std::snprintf(buffer, sizeof(buffer), "  %-14s %12s %12s %12s\n", label.c_str(),
                  baseline.c_str(), loaded.c_str(), delta.c_str());
    return buffer;
}

std::string signed_delta(double from, double to, int decimals) {
    const double d = to - from;
    return (d >= 0 ? "+" : "") + fixed(d, decimals);
}

}  // namespace

std::string report(const Summary& loaded, const Summary* baseline, const Verdict& verdict) {
    const auto base = [&](auto field, int decimals) {
        return baseline != nullptr ? fixed(static_cast<double>(field(*baseline)), decimals) : "-";
    };
    std::string out = "cyclictest, latency in microseconds\n";
    out += row("", baseline != nullptr ? "without" : "", "with the web",
               baseline != nullptr ? "growth" : "");
    out += row("threads", baseline != nullptr ? std::to_string(baseline->threads) : "-",
               std::to_string(loaded.threads), "");
    out += row("cycles", baseline != nullptr ? std::to_string(baseline->cycles) : "-",
               std::to_string(loaded.cycles), "");
    out += row("max", base([](const Summary& s) { return s.max_us; }, 0),
               std::to_string(loaded.max_us),
               baseline != nullptr ? signed_delta(static_cast<double>(baseline->max_us),
                                                  static_cast<double>(loaded.max_us), 0)
                                   : "");
    out +=
        row("average", base([](const Summary& s) { return s.avg_us; }, 1), fixed(loaded.avg_us, 1),
            baseline != nullptr ? signed_delta(baseline->avg_us, loaded.avg_us, 1) : "");
    const auto optional_us = [](const std::optional<std::uint64_t>& v) {
        return v ? std::to_string(*v) : std::string("-");
    };
    out += row("99th", baseline != nullptr ? optional_us(baseline->p99_us) : "-",
               optional_us(loaded.p99_us),
               baseline != nullptr && baseline->p99_us && loaded.p99_us
                   ? signed_delta(static_cast<double>(*baseline->p99_us),
                                  static_cast<double>(*loaded.p99_us), 0)
                   : "");
    out += row("99.9th", baseline != nullptr ? optional_us(baseline->p999_us) : "-",
               optional_us(loaded.p999_us),
               baseline != nullptr && baseline->p999_us && loaded.p999_us
                   ? signed_delta(static_cast<double>(*baseline->p999_us),
                                  static_cast<double>(*loaded.p999_us), 0)
                   : "");
    out += "checks:\n";
    for (const Check& c : verdict.checks) {
        out +=
            std::string("  ") + (c.passed ? "PASS  " : "FAIL  ") + c.name + ": " + c.detail + "\n";
    }
    out += std::string("verdict: ") + (verdict.passed ? "PASS" : "FAIL") + "\n";
    return out;
}

namespace {

json summary_json(const Summary& s) {
    json j = {
        {"threads", s.threads}, {"cycles", s.cycles}, {"max_us", s.max_us}, {"avg_us", s.avg_us}};
    j["p99_us"]  = s.p99_us ? json(*s.p99_us) : json(nullptr);
    j["p999_us"] = s.p999_us ? json(*s.p999_us) : json(nullptr);
    return j;
}

json optional_json(const std::optional<std::uint64_t>& v) {
    return v ? json(*v) : json(nullptr);
}

}  // namespace

std::string report_json(const Summary& loaded, const Summary* baseline,
                        const Thresholds& thresholds, const Verdict& verdict) {
    json document;
    document["passed"]     = verdict.passed;
    document["loaded"]     = summary_json(loaded);
    document["baseline"]   = baseline != nullptr ? summary_json(*baseline) : json(nullptr);
    document["thresholds"] = {{"deadline_us", optional_json(thresholds.deadline_us)},
                              {"max_delta_us", optional_json(thresholds.max_delta_us)},
                              {"max_p999_us", optional_json(thresholds.max_p999_us)},
                              {"min_cycles", thresholds.min_cycles}};
    json checks            = json::array();
    for (const Check& c : verdict.checks) {
        checks.push_back({{"name", c.name}, {"passed", c.passed}, {"detail", c.detail}});
    }
    document["checks"] = checks;
    return document.dump(2) + "\n";
}

}  // namespace rt_eval
}  // namespace webhmi
