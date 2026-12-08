// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The JSON Schema in docs/config/ is for editors, and the program's own validation
// is authoritative. A schema that has drifted from the program is worse than none
// (an editor says a file is fine and the daemon refuses it, or the reverse), so it
// is held to the program from both sides: what the program writes is valid
// against it, and on a table of files the schema and the program agree, with the
// few things a schema cannot say listed as what they are.

#include <nlohmann/json.hpp>  // IWYU pragma: keep

#include <fstream>
#include <ios>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "openapi_validator.h"
#include "webhmi/config/config.h"
#include "webhmi/config/profiles.h"

using namespace webhmi::config;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::Json;
using webhmi::testing_support::OpenApiValidator;

namespace {

Json load_schema() {
    const std::string path =
        std::string(WEBHMI_SOURCE_DIR) + "/docs/config/webhmi-config.schema.json";
    const std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open " + path);
    }
    std::stringstream text;
    text << in.rdbuf();
    return Json::parse(text.str());
}

class ConfigSchema : public ::testing::Test {
protected:
    void SetUp() override { schema_ = load_schema(); }

    std::vector<std::string> schema_problems(const std::string& text) const {
        const OpenApiValidator validator(schema_);
        return validator.validate(schema_, Json::parse(text));
    }

    Json schema_;
};

}  // namespace

TEST_F(ConfigSchema, UsesOnlyWhatTheTestsValidatorUnderstands) {
    // The root has the metadata of a schema document; what is checked is the rest.
    Json body = schema_;
    for (const char* meta : {"$schema", "title", "version", "description"}) {
        body.erase(meta);
    }
    const OpenApiValidator validator(schema_);
    const auto problems = validator.unsupported(body);
    EXPECT_TRUE(problems.empty()) << (problems.empty() ? "" : problems.front());
}

TEST_F(ConfigSchema, EverythingTheProgramWritesIsValidAgainstIt) {
    for (const std::string& name : profile_names()) {
        const std::string written = to_json(load_profile(name).config);
        const auto problems       = schema_problems(written);
        EXPECT_TRUE(problems.empty()) << name << ": " << (problems.empty() ? "" : problems.front());
    }
}

TEST_F(ConfigSchema, EveryProfileNameIsInItsEnumAndNoOtherIs) {
    std::vector<std::string> in_schema;
    for (const Json& name : schema_["properties"]["profile"]["enum"]) {
        in_schema.push_back(name.get<std::string>());
    }
    EXPECT_EQ(in_schema, profile_names());
}

TEST_F(ConfigSchema, TheSchemaAndTheProgramAgreeOnWhatIsAndIsNotAValidFile) {
    struct Sample {
        const char* text;
        bool valid;
    };
    const Sample samples[] = {
        // Valid
        {"{}", true},
        {R"({"$schema":"x","profile":"dedicated"})", true},
        {R"({"server":{"port":9000,"listen":"127.0.0.2","allowed_hosts":["localhost"],"trust_forwarded_for":true}})",
         true},
        {R"({"resources":{"cpu_affinity":[0,1],"scheduler":"batch","nice":19}})", true},
        {R"({"resources":{"memory_limit_bytes":0}})", true},
        {R"({"log":{"level":"debug"},"auth":{"mode":"none"}})", true},
        {R"({"server":{"threads":64,"max_connections":1024},"telemetry":{"rate_hz":1000}})", true},
        {R"({"telemetry":{"slow_client":"drop","slow_client_ms":100}})", true},
        {R"({"telemetry":{"slow_client":"disconnect","slow_client_ms":600000}})", true},
        // Unknown keys, at each level
        {R"({"thread":4})", false},
        {R"({"server":{"thread":4}})", false},
        {R"({"resources":{"cpu":[1]}})", false},
        {R"({"Profile":"minimal"})", false},
        // Wrong types
        {R"({"server":{"port":"80"}})", false},
        {R"({"server":{"threads":2.5}})", false},
        {R"({"server":{"listen":5}})", false},
        {R"({"server":5})", false},
        {R"({"resources":{"cpu_affinity":3}})", false},
        {R"({"resources":{"cpu_affinity":["0"]}})", false},
        {R"({"profile":3})", false},
        // Out of range, both ways
        {R"({"server":{"port":65536}})", false},
        {R"({"server":{"threads":0}})", false},
        {R"({"server":{"threads":65}})", false},
        {R"({"server":{"max_connections":0}})", false},
        {R"({"server":{"max_connections":1025}})", false},
        {R"({"server":{"max_body_bytes":16777217}})", false},
        {R"({"server":{"read_timeout_ms":0}})", false},
        {R"({"server":{"idle_timeout_ms":600001}})", false},
        {R"({"bridge":{"stale_after_ms":0}})", false},
        {R"({"telemetry":{"rate_hz":1001}})", false},
        {R"({"telemetry":{"max_websockets":-1}})", false},
        {R"({"telemetry":{"slow_client_ms":99}})", false},
        {R"({"telemetry":{"slow_client_ms":600001}})", false},
        {R"({"resources":{"nice":-1}})", false},
        {R"({"resources":{"nice":20}})", false},
        {R"({"resources":{"cpu_affinity":[1024]}})", false},
        {R"({"resources":{"memory_limit_bytes":68719476737}})", false},
        // Enums
        {R"({"telemetry":{"slow_client":"ignore"}})", false},
        {R"({"profile":"Shared"})", false},
        {R"({"resources":{"scheduler":"fifo"}})", false},
        {R"({"log":{"level":"trace"}})", false},
        // Strings
        {R"({"server":{"listen":""}})", false},
        {R"({"bridge":{"region":"/"}})", false},
        {R"({"auth":{"mode":""}})", false},
    };
    for (const Sample& s : samples) {
        const bool schema_says  = schema_problems(s.text).empty();
        const bool program_says = load_config(s.text).ok();
        EXPECT_EQ(schema_says, s.valid) << "the schema about " << s.text;
        EXPECT_EQ(program_says, s.valid) << "the program about " << s.text;
    }
}

// What a schema cannot say, and only the program checks: the constraints between
// settings, a list without repeats, a memory limit that is none or not too small,
// the characters of a region name. The schema is silent about them, which is the
// right side to err on: an editor that does not warn is not a daemon that starts.
TEST_F(ConfigSchema, WhatOnlyTheProgramChecksIsWhatTheSchemaDocumentsAsSuch) {
    const char* const only_the_program[] = {
        R"({"server":{"threads":8,"max_connections":4}})",
        R"({"telemetry":{"max_websockets":17}})",
        R"({"resources":{"cpu_affinity":[1,1]}})",
        R"({"resources":{"memory_limit_bytes":1}})",
        R"({"bridge":{"region":"no-slash"}})",
        R"({"auth":{"mode":"UPPER"}})",
        R"({"server":{"listen":"0.0.0.0"}})",
        R"({"server":{"allowed_hosts":["Hmi.Example"]}})",
    };
    for (const char* text : only_the_program) {
        EXPECT_TRUE(schema_problems(text).empty()) << "the schema cannot see this: " << text;
        EXPECT_FALSE(load_config(text).ok()) << "the program does: " << text;
    }
    const std::string description = schema_["description"].get<std::string>();
    for (const char* mentioned : {"WebSockets", "twice", "stacks of the threads", "region name",
                                  "does not listen on the loopback"}) {
        EXPECT_NE(description.find(mentioned), std::string::npos)
            << "the schema should say it does not check: " << mentioned;
    }
}
