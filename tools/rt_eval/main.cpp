// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
//   webhmi-rt-eval --loaded FILE [--baseline FILE] [--deadline-us N] [--max-delta-us N]
//                  [--max-p999-us N] [--min-cycles N] [--json FILE]
//
// Reads the --json of cyclictest, with the web side running (--loaded) and, if there is one,
// without it (--baseline), prints the comparison and the verdict, and exits 0 if it passes, 1 if
// a check fails, 2 if the command line or a file is wrong. See rt_eval.h.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

#include "rt_eval/rt_eval.h"

namespace {

namespace rt = webhmi::rt_eval;

bool read_file(const std::string& path, std::string* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::ostringstream text;
    text << in.rdbuf();
    *out = text.str();
    return true;
}

bool number(const char* text, std::uint64_t* out) {
    char* end                      = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (text[0] == '\0' || text[0] == '-' || end == text || *end != '\0') {
        return false;
    }
    *out = value;
    return true;
}

const char* kUsage =
    "usage: webhmi-rt-eval --loaded FILE [--baseline FILE] [--deadline-us N] [--max-delta-us N]\n"
    "                      [--max-p999-us N] [--min-cycles N] [--json FILE]\n"
    "\n"
    "  --loaded FILE      cyclictest --json of the run with the web side up\n"
    "  --baseline FILE    the same without it, for the growth\n"
    "  --deadline-us N    the worst latency may not exceed N\n"
    "  --max-delta-us N   nor grow by more than N over the baseline\n"
    "  --max-p999-us N    nor the 99.9th percentile exceed N (needs cyclictest --histogram)\n"
    "  --min-cycles N     a run shorter than N cycles proves nothing (default 1000)\n"
    "  --json FILE        also write the verdict as JSON\n"
    "\n"
    "Exit status: 0 passed, 1 a check failed, 2 bad command line or file.\n";

}  // namespace

int main(int argc, char** argv) {
    std::string loaded_path;
    std::string baseline_path;
    std::string json_path;
    rt::Thresholds thresholds;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--help" || option == "-h") {
            std::fputs(kUsage, stdout);
            return 0;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "webhmi-rt-eval: option '%s' needs a value\n\n%s", option.c_str(),
                         kUsage);
            return 2;
        }
        const char* value = argv[++i];
        std::uint64_t n   = 0;
        if (option == "--loaded") {
            loaded_path = value;
        } else if (option == "--baseline") {
            baseline_path = value;
        } else if (option == "--json") {
            json_path = value;
        } else if (option == "--deadline-us" || option == "--max-delta-us" ||
                   option == "--max-p999-us" || option == "--min-cycles") {
            if (!number(value, &n)) {
                std::fprintf(stderr, "webhmi-rt-eval: bad value '%s' for %s (a whole number)\n",
                             value, option.c_str());
                return 2;
            }
            if (option == "--deadline-us") {
                thresholds.deadline_us = n;
            } else if (option == "--max-delta-us") {
                thresholds.max_delta_us = n;
            } else if (option == "--max-p999-us") {
                thresholds.max_p999_us = n;
            } else {
                thresholds.min_cycles = n;
            }
        } else {
            std::fprintf(stderr, "webhmi-rt-eval: unknown option '%s'\n\n%s", option.c_str(),
                         kUsage);
            return 2;
        }
    }
    if (loaded_path.empty()) {
        std::fprintf(stderr, "webhmi-rt-eval: --loaded is needed\n\n%s", kUsage);
        return 2;
    }

    const auto load = [](const std::string& path, rt::Summary* summary) {
        std::string text;
        if (!read_file(path, &text)) {
            std::fprintf(stderr, "webhmi-rt-eval: cannot read '%s'\n", path.c_str());
            return false;
        }
        rt::RunResult run;
        std::string error;
        if (!rt::parse_cyclictest(text, &run, &error)) {
            std::fprintf(stderr, "webhmi-rt-eval: '%s': %s\n", path.c_str(), error.c_str());
            return false;
        }
        *summary = rt::summarize(run);
        return true;
    };

    rt::Summary loaded;
    rt::Summary baseline;
    if (!load(loaded_path, &loaded)) {
        return 2;
    }
    if (!baseline_path.empty() && !load(baseline_path, &baseline)) {
        return 2;
    }
    const rt::Summary* base = baseline_path.empty() ? nullptr : &baseline;

    const rt::Verdict verdict = rt::evaluate(loaded, base, thresholds);
    std::fputs(rt::report(loaded, base, verdict).c_str(), stdout);
    if (!json_path.empty()) {
        std::ofstream out(json_path, std::ios::binary);
        out << rt::report_json(loaded, base, thresholds, verdict);
        if (!out) {
            std::fprintf(stderr, "webhmi-rt-eval: cannot write '%s'\n", json_path.c_str());
            return 2;
        }
    }
    return verdict.passed ? 0 : 1;
}
