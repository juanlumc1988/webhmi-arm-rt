// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support for the configuration tests: a baseline to put a file's overrides
// over, so that a test says only what it is about.

#ifndef WEBHMI_TESTS_CONFIG_TEST_UTIL_H
#define WEBHMI_TESTS_CONFIG_TEST_UTIL_H

#include <nlohmann/json.hpp>  // IWYU pragma: keep

#include <algorithm>
#include <string>

#include "webhmi/config/config.h"

namespace webhmi {
namespace testing_support {

// A complete, valid configuration file: every key given. Its figures leave room
// on every side (threads 4 of 64 connections, 16 WebSockets), so that a test can
// move one setting to the edge of its range without running into the constraints
// between settings.
constexpr const char* kCompleteValid = R"({
  "server": {
    "listen": "127.0.0.1",
    "port": 8080,
    "threads": 4,
    "max_connections": 64,
    "max_body_bytes": 262144,
    "read_timeout_ms": 5000,
    "write_timeout_ms": 5000,
    "idle_timeout_ms": 10000
  },
  "bridge": { "region": "/webhmi", "stale_after_ms": 1000 },
  "frontend": { "static_dir": "" },
  "auth": { "mode": "none" },
  "telemetry": { "rate_hz": 50, "max_websockets": 16 },
  "resources": {
    "cpu_affinity": [],
    "scheduler": "other",
    "nice": 0,
    "memory_limit_bytes": 0
  },
  "log": { "level": "info" }
})";

// All the problems of a file as "path: message" lines, for readable failures.
inline std::string describe(const config::LoadResult& r) {
    std::string out;
    for (const config::Diagnostic& d : r.problems) {
        out += "\n  " + config::format(d);
    }
    return out;
}

inline bool has_problem_at(const config::LoadResult& r, const std::string& path) {
    return std::any_of(r.problems.begin(), r.problems.end(),
                       [&](const config::Diagnostic& d) { return d.path == path; });
}

inline std::string message_at(const config::LoadResult& r, const std::string& path) {
    for (const config::Diagnostic& d : r.problems) {
        if (d.path == path) {
            return d.message;
        }
    }
    return "<none>";
}

// A file that overrides one key of one section, as text.
inline std::string with(const std::string& section, const std::string& key,
                        const std::string& value) {
    return "{\"" + section + "\":{\"" + key + "\":" + value + "}}";
}

// What the configuration is for `overrides` laid over the baseline above. Text
// that is not a JSON object is handed to load_config() as it is, so that the
// reading of bad text can be tested through the same function.
inline config::LoadResult load_file(const std::string& overrides) {
    nlohmann::json over;
    try {
        over = nlohmann::json::parse(overrides);
    } catch (const nlohmann::json::exception&) {
        return config::load_config(overrides);
    }
    if (!over.is_object()) {
        return config::load_config(overrides);
    }
    nlohmann::json doc = nlohmann::json::parse(kCompleteValid);
    doc.merge_patch(over);
    return config::load_config(doc.dump());
}

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_CONFIG_TEST_UTIL_H
