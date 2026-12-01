// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "strict_json.h"

#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "webhmi/config/config.h"

namespace webhmi {
namespace config {

namespace {

using nlohmann::json;

// Where the parser is, to name the key a problem is about. One frame per object
// or array being read.
struct Frame {
    bool is_array     = false;
    std::size_t index = 0;       // arrays: the element being read
    std::string key;             // objects: the key being read
    std::set<std::string> seen;  // objects: the keys so far
};

std::string path_of(const std::vector<Frame>& frames) {
    std::string path;
    for (const Frame& f : frames) {
        if (f.is_array) {
            path += "[" + std::to_string(f.index) + "]";
        } else if (!f.key.empty()) {
            if (!path.empty()) {
                path += ".";
            }
            path += f.key;
        }
    }
    return path;
}

// Strips "[json.exception.parse_error.101] " from what nlohmann says.
std::string message_of(const std::string& what) {
    const std::size_t close = what.find("] ");
    return close == std::string::npos ? what : what.substr(close + 2);
}

}  // namespace

bool parse_strict(const std::string& text, json* out, std::vector<Diagnostic>* problems) {
    if (text.size() > kMaxConfigBytes) {
        problems->push_back({"", "the configuration is " + std::to_string(text.size()) +
                                     " bytes, more than the limit of " +
                                     std::to_string(kMaxConfigBytes)});
        return false;
    }
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        problems->push_back({"", "the configuration is empty"});
        return false;
    }

    std::vector<Diagnostic> found;
    std::vector<Frame> frames;
    bool too_deep = false;

    const auto callback = [&](int depth, json::parse_event_t event, json& parsed) {
        switch (event) {
        case json::parse_event_t::object_start:
        case json::parse_event_t::array_start: {
            if (depth + 1 > kMaxJsonDepth && !too_deep) {
                too_deep = true;
                found.push_back(
                    {path_of(frames),
                     "nested more than " + std::to_string(kMaxJsonDepth) + " levels deep"});
            }
            Frame f;
            f.is_array = event == json::parse_event_t::array_start;
            frames.push_back(std::move(f));
            break;
        }
        case json::parse_event_t::key: {
            Frame& top = frames.back();
            top.key    = parsed.get<std::string>();
            if (!top.seen.insert(top.key).second) {
                found.push_back({path_of(frames), "the key appears more than once"});
            }
            break;
        }
        case json::parse_event_t::object_end:
        case json::parse_event_t::array_end:
            frames.pop_back();
            if (!frames.empty() && frames.back().is_array) {
                ++frames.back().index;
            }
            break;
        case json::parse_event_t::value:
            if (parsed.is_null()) {
                found.push_back({path_of(frames), "null is not a value this file may have"});
            }
            if (!frames.empty() && frames.back().is_array) {
                ++frames.back().index;
            }
            break;
        }
        return true;
    };

    json result;
    try {
        result = json::parse(text, callback, /*allow_exceptions=*/true, /*ignore_comments=*/false);
    } catch (const json::exception& e) {
        problems->push_back({"", "not valid JSON: " + message_of(e.what())});
        return false;
    }
    if (!found.empty()) {
        problems->insert(problems->end(), found.begin(), found.end());
        return false;
    }
    *out = std::move(result);
    return true;
}

// Recursion over the nesting of a document that parse_strict() has already
// limited to kMaxJsonDepth levels.
void merge_into(json* base, const json& overrides) {  // NOLINT(misc-no-recursion)
    if (!base->is_object() || !overrides.is_object()) {
        *base = overrides;
        return;
    }
    for (auto it = overrides.begin(); it != overrides.end(); ++it) {
        if (base->contains(it.key())) {
            merge_into(&(*base)[it.key()], it.value());
        } else {
            (*base)[it.key()] = it.value();
        }
    }
}

}  // namespace config
}  // namespace webhmi
