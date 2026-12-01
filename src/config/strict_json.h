// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Private to the configuration: JSON read the way a configuration file must be.
// nlohmann/json is included only from the sources of this library, never from its
// public headers.

#ifndef WEBHMI_CONFIG_STRICT_JSON_H
#define WEBHMI_CONFIG_STRICT_JSON_H

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <string>
#include <vector>

#include "webhmi/config/config.h"

namespace webhmi {
namespace config {

// The deepest nesting accepted. The configuration has three levels; anything
// deeper is a mistake or an attack.
constexpr int kMaxJsonDepth = 8;

// Parses `text` as exactly one JSON value, and refuses what JSON allows but a
// configuration must not have: a key twice in one object, `null`, nesting deeper
// than kMaxJsonDepth, text longer than kMaxConfigBytes. Comments and trailing
// commas are not JSON and are refused as syntax errors. On failure `*problems`
// has every one found (a syntax error, being fatal, is the only one then) and
// `*out` is left alone.
bool parse_strict(const std::string& text, nlohmann::json* out, std::vector<Diagnostic>* problems);

// Lays `overrides` over `*base`: objects merge key by key, anything else (a
// scalar, an array) replaces what is there.
void merge_into(nlohmann::json* base, const nlohmann::json& overrides);

}  // namespace config
}  // namespace webhmi

#endif  // WEBHMI_CONFIG_STRICT_JSON_H
