// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: the document of the telemetry WebSocket's messages
// (docs/api/telemetry-websocket.json) and a way to hold what the server sends to it.

#ifndef WEBHMI_TESTS_WS_SCHEMA_H
#define WEBHMI_TESTS_WS_SCHEMA_H

#include <fstream>
#include <ios>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include "openapi_validator.h"

namespace webhmi {
namespace testing_support {

inline Json load_telemetry_document() {
    const std::string path = std::string(WEBHMI_SOURCE_DIR) + "/docs/api/telemetry-websocket.json";
    const std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open " + path);
    }
    std::stringstream text;
    text << in.rdbuf();
    return Json::parse(text.str());
}

// What is wrong with `text` as an instance of the schema `name` of the document; empty if nothing.
inline std::vector<std::string> telemetry_problems(const std::string& name,
                                                   const std::string& text) {
    static const OpenApiValidator validator(load_telemetry_document());
    const Json value = Json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (value.is_discarded()) {
        return {"not JSON: " + text};
    }
    return validator.validate(Json{{"$ref", "#/components/schemas/" + name}}, value);
}

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_WS_SCHEMA_H
