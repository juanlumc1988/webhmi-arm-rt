// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: golden files, the expected output of something kept in the
// repository so that a change to it is a change anyone can see in a diff.
//
// Run with WEBHMI_UPDATE_GOLDEN=1 to write the files instead of comparing with
// them, then look at what changed in git before committing it: a golden file that
// is regenerated without being read is not a test.

#ifndef WEBHMI_TESTS_GOLDEN_H
#define WEBHMI_TESTS_GOLDEN_H

#include <cstdlib>
#include <fstream>
#include <ios>
#include <sstream>
#include <string>

namespace webhmi {
namespace testing_support {

inline std::string golden_path(const std::string& name) {
    return std::string(WEBHMI_SOURCE_DIR) + "/tests/golden/" + name;
}

// Whether `actual` is what the golden file `name` holds. False, with `*why` saying
// so, if it is not or the file cannot be read.
inline bool matches_golden(const std::string& name, const std::string& actual, std::string* why) {
    const std::string path = golden_path(name);
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read by one test thread, nothing sets it
    const char* update = std::getenv("WEBHMI_UPDATE_GOLDEN");
    if (update != nullptr && std::string(update) == "1") {
        std::ofstream out(path, std::ios::binary);
        out << actual;
        return static_cast<bool>(out);
    }
    const std::ifstream in(path, std::ios::binary);
    if (!in) {
        *why = "cannot open " + path + " (WEBHMI_UPDATE_GOLDEN=1 writes it)";
        return false;
    }
    std::stringstream expected;
    expected << in.rdbuf();
    if (expected.str() != actual) {
        *why = path + " differs from what is produced now.\n--- expected ---\n" + expected.str() +
               "--- actual ---\n" + actual;
        return false;
    }
    return true;
}

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_GOLDEN_H
