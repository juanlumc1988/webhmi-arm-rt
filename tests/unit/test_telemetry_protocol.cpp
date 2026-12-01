// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// E4.4: the protocol of the telemetry WebSocket, version 1. What a client may say is tested as what
// a stranger sends (it is refused by kind, and never throws), and what the server says is held to
// docs/api/telemetry-websocket.json: a message with a field the document does not describe, or
// without one it does, fails here, as the HTTP API's does against its own.

#include "webhmi/telemetry/protocol.h"

#include <cstdint>
#include <exception>
#include <fstream>
#include <ios>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <gtest/gtest.h>

#include "openapi_validator.h"
#include "webhmi/telemetry/frame.h"

namespace {

using Json = nlohmann::json;
using webhmi::telemetry::ClientMessageKind;
using webhmi::telemetry::make_error;
using webhmi::telemetry::make_pong;
using webhmi::telemetry::parse_client_message;
using webhmi::telemetry::SignalSample;
using webhmi::testing_support::OpenApiValidator;

Json load_document() {
    const std::string path = std::string(WEBHMI_SOURCE_DIR) + "/docs/api/telemetry-websocket.json";
    const std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open " + path);
    }
    std::stringstream text;
    text << in.rdbuf();
    return Json::parse(text.str());
}

Json ref(const std::string& name) {
    return Json{{"$ref", "#/components/schemas/" + name}};
}

class TelemetryProtocol : public ::testing::Test {
protected:
    void SetUp() override {
        try {
            validator_ = std::make_unique<OpenApiValidator>(load_document());
        } catch (const std::exception& e) {
            FAIL() << "cannot load docs/api/telemetry-websocket.json: " << e.what();
        }
    }

    std::vector<std::string> problems(const std::string& schema, const std::string& text) const {
        return validator_->validate(ref(schema), Json::parse(text));
    }

    std::unique_ptr<OpenApiValidator> validator_;
};

}  // namespace

// ---- what a client says -----------------------------------------------------------------

TEST(TelemetryClientMessage, APingWithOrWithoutAnId) {
    EXPECT_EQ(parse_client_message(R"({"v":1,"type":"ping"})").kind, ClientMessageKind::kPing);
    const auto with_string = parse_client_message(R"({"v":1,"type":"ping","id":"a1"})");
    EXPECT_EQ(with_string.kind, ClientMessageKind::kPing);
    EXPECT_EQ(with_string.detail, R"("a1")") << "the id as JSON, to be repeated as it came";
    const auto with_number = parse_client_message(R"({"v":1,"type":"ping","id":-12})");
    EXPECT_EQ(with_number.kind, ClientMessageKind::kPing);
    EXPECT_EQ(with_number.detail, "-12");
    const auto escaped = parse_client_message(R"({"v":1,"type":"ping","id":"a\"b\né"})");
    EXPECT_EQ(escaped.kind, ClientMessageKind::kPing);
    EXPECT_EQ(Json::parse(escaped.detail), Json("a\"b\n\xC3\xA9"))
        << "and what is repeated is JSON";
}

TEST(TelemetryClientMessage, FieldsItDoesNotKnowAreIgnoredSoThatTheProtocolCanGrow) {
    EXPECT_EQ(parse_client_message(R"({"v":1,"type":"ping","later":{"a":[1,2]},"id":1})").kind,
              ClientMessageKind::kPing);
}

TEST(TelemetryClientMessage, AnIdThatIsNotAShortStringOrAnIntegerIsNotAMessage) {
    for (const char* text :
         {R"({"v":1,"type":"ping","id":1.5})", R"({"v":1,"type":"ping","id":null})",
          R"({"v":1,"type":"ping","id":true})", R"({"v":1,"type":"ping","id":[1]})",
          R"({"v":1,"type":"ping","id":{"a":1}})"}) {
        EXPECT_EQ(parse_client_message(text).kind, ClientMessageKind::kBadShape) << text;
    }
    const std::string at_limit = R"({"v":1,"type":"ping","id":")" + std::string(64, 'x') + "\"}";
    EXPECT_EQ(parse_client_message(at_limit).kind, ClientMessageKind::kPing);
    const std::string over = R"({"v":1,"type":"ping","id":")" + std::string(65, 'x') + "\"}";
    EXPECT_EQ(parse_client_message(over).kind, ClientMessageKind::kBadShape)
        << "the answer is bounded by the question";
}

TEST(TelemetryClientMessage, WhatIsNotJsonIsBadJson) {
    for (const char* text :
         {"", "ping", "{", R"({"v":1,"type":"ping"} trailing)", R"({"v":1,)", "\xFF\xFE", "nul"}) {
        EXPECT_EQ(parse_client_message(text).kind, ClientMessageKind::kBadJson) << text;
    }
}

TEST(TelemetryClientMessage, JsonThatIsNotAMessageIsBadShape) {
    for (const char* text : {"[]", "1", "\"ping\"", "null", "true", "{}", R"({"type":"ping"})",
                             R"({"v":"1","type":"ping"})", R"({"v":1.0,"type":"ping"})",
                             R"({"v":-1,"type":"ping"})", R"({"v":null,"type":"ping"})",
                             R"({"v":1})", R"({"v":1,"type":5})", R"({"v":1,"type":null})"}) {
        EXPECT_EQ(parse_client_message(text).kind, ClientMessageKind::kBadShape) << text;
    }
}

TEST(TelemetryClientMessage, AVersionOtherThanOneIsNamedAsSuch) {
    for (const char* text : {R"({"v":0,"type":"ping"})", R"({"v":2,"type":"ping"})",
                             R"({"v":18446744073709551615,"type":"ping"})"}) {
        EXPECT_EQ(parse_client_message(text).kind, ClientMessageKind::kUnsupportedVersion) << text;
    }
    // The version is judged before the rest: a message of a version we do not know is not
    // called malformed for what it says in a way this version does not define.
    EXPECT_EQ(parse_client_message(R"({"v":2})").kind, ClientMessageKind::kUnsupportedVersion);
}

TEST(TelemetryClientMessage, ATypeThatIsNotKnownIsNotAnErrorOfTheConnection) {
    for (const char* text : {R"({"v":1,"type":"subscribe"})", R"({"v":1,"type":"PING"})",
                             R"({"v":1,"type":""})", R"({"v":1,"type":"ping "})"}) {
        EXPECT_EQ(parse_client_message(text).kind, ClientMessageKind::kUnknownType) << text;
    }
}

TEST(TelemetryClientMessage, DeepNestingFromAStrangerIsRefusedAndDoesNotOverflowAStack) {
    // 4 KiB is the most a message is, and fits 2000 levels of array.
    const std::string deep_open = std::string(2000, '[');
    EXPECT_EQ(parse_client_message(deep_open).kind, ClientMessageKind::kBadJson);
    const std::string deep_closed = std::string(2000, '[') + std::string(2000, ']');
    const auto kind               = parse_client_message(deep_closed).kind;
    EXPECT_TRUE(kind == ClientMessageKind::kBadShape || kind == ClientMessageKind::kBadJson);
    std::string deep_object;
    for (int i = 0; i < 700; ++i) {
        deep_object += R"({"a":)";
    }
    deep_object += "1" + std::string(700, '}');
    EXPECT_EQ(parse_client_message(deep_object).kind, ClientMessageKind::kBadShape)
        << "it is an object, with no version";
}

// ---- what the server says ---------------------------------------------------------------

TEST(TelemetryServerMessage, APongRepeatsTheIdAsItCame) {
    EXPECT_EQ(make_pong(""), R"({"v":1,"type":"pong"})");
    EXPECT_EQ(make_pong(R"("a1")"), R"({"v":1,"type":"pong","id":"a1"})");
    EXPECT_EQ(make_pong("42"), R"({"v":1,"type":"pong","id":42})");
}

TEST(TelemetryServerMessage, AnErrorEscapesWhatItSaysAndDoesNotChokeOnBytesThatAreNotUtf8) {
    const std::string quoted = make_error("bad_json", "he said \"no\"\n\\", false);
    EXPECT_EQ(Json::parse(quoted).at("message"), Json("he said \"no\"\n\\"));
    Json parsed;
    EXPECT_NO_THROW(parsed = Json::parse(make_error("x", "caf\xC3 broken", false)));
    EXPECT_EQ(make_error("unknown_type", "m", false),
              R"({"v":1,"type":"error","code":"unknown_type","message":"m"})");
    EXPECT_EQ(
        make_error("unsupported_version", "m", true),
        R"({"v":1,"type":"error","code":"unsupported_version","message":"m","supported":[1]})");
}

// ---- held to the document ---------------------------------------------------------------

TEST_F(TelemetryProtocol, TheDocumentUsesOnlyWhatTheTestsValidatorUnderstands) {
    for (const char* name : {"Signal", "TelemetryFrame", "ClientPing", "Pong", "Error"}) {
        EXPECT_TRUE(validator_->unsupported(ref(name)).empty())
            << name << ": a keyword the tests would quietly stop checking";
    }
}

TEST_F(TelemetryProtocol, EveryExampleOfTheDocumentIsAValidInstanceOfItsSchema) {
    const Json& schemas = validator_->document().at("components").at("schemas");
    for (auto it = schemas.begin(); it != schemas.end(); ++it) {
        ASSERT_TRUE(it.value().contains("example")) << it.key() << " has no example";
        const auto issues = validator_->validate(ref(it.key()), it.value().at("example"));
        EXPECT_TRUE(issues.empty()) << it.key() << ": " << (issues.empty() ? "" : issues[0]);
    }
}

TEST_F(TelemetryProtocol, TheFramesTheServerBuildsConformToIt) {
    using webhmi::telemetry::build_telemetry_frame;
    EXPECT_TRUE(problems("TelemetryFrame", build_telemetry_frame(1, 0, 0, {})).empty());
    EXPECT_TRUE(problems("TelemetryFrame",
                         build_telemetry_frame(
                             2, 7, 3, {SignalSample{1, -5, 40, 98700, 0}, {2, 7, 41, 98750, 4}}))
                    .empty());
    // The extremes of every field.
    const auto issues = problems(
        "TelemetryFrame",
        build_telemetry_frame(std::numeric_limits<std::uint64_t>::max(),
                              std::numeric_limits<std::uint32_t>::max(),
                              std::numeric_limits<std::uint32_t>::max(),
                              {SignalSample{65535, std::numeric_limits<std::int64_t>::min(),
                                            std::numeric_limits<std::uint32_t>::max(),
                                            std::numeric_limits<std::uint64_t>::max(), 65535}}));
    EXPECT_TRUE(issues.empty()) << (issues.empty() ? "" : issues[0]);
}

TEST_F(TelemetryProtocol, ThePongsAndTheErrorsTheServerBuildsConformToIt) {
    EXPECT_TRUE(problems("Pong", make_pong("")).empty());
    EXPECT_TRUE(problems("Pong", make_pong(R"("a1")")).empty());
    EXPECT_TRUE(problems("Pong", make_pong("-3")).empty());
    for (const char* code : {"bad_json", "bad_message", "unsupported_version", "unknown_type"}) {
        EXPECT_TRUE(problems("Error", make_error(code, "something", false)).empty()) << code;
    }
    EXPECT_TRUE(problems("Error", make_error("unsupported_version", "m", true)).empty());
}

TEST_F(TelemetryProtocol, ThePingsAClientMaySendConformToIt) {
    for (const char* text : {R"({"v":1,"type":"ping"})", R"({"v":1,"type":"ping","id":"x"})",
                             R"({"v":1,"type":"ping","id":9,"anything":"else"})"}) {
        EXPECT_TRUE(problems("ClientPing", text).empty()) << text;
        EXPECT_EQ(parse_client_message(text).kind, ClientMessageKind::kPing)
            << text << ": the schema and the parser agree";
    }
}

TEST_F(TelemetryProtocol, TheDocumentRefusesWhatItShould) {
    // A frame with a field the document does not describe, one missing, and one of the wrong kind:
    // the checks are not vacuous.
    const std::string frame =
        webhmi::telemetry::build_telemetry_frame(1, 0, 0, {SignalSample{1, 1, 1, 1, 0}});
    Json extra   = Json::parse(frame);
    extra["new"] = 1;
    EXPECT_FALSE(validator_->validate(ref("TelemetryFrame"), extra).empty());
    Json missing = Json::parse(frame);
    missing.erase("coalesced");
    EXPECT_FALSE(validator_->validate(ref("TelemetryFrame"), missing).empty());
    Json wrong   = Json::parse(frame);
    wrong["seq"] = "1";
    EXPECT_FALSE(validator_->validate(ref("TelemetryFrame"), wrong).empty());
    Json zero   = Json::parse(frame);
    zero["seq"] = 0;
    EXPECT_FALSE(validator_->validate(ref("TelemetryFrame"), zero).empty())
        << "frames are numbered from 1";
    Json version = Json::parse(frame);
    version["v"] = 2;
    EXPECT_FALSE(validator_->validate(ref("TelemetryFrame"), version).empty());
    Json signal                = Json::parse(frame);
    signal["signals"][0]["id"] = 65536;
    EXPECT_FALSE(validator_->validate(ref("TelemetryFrame"), signal).empty());
    Json code    = Json::parse(make_error("bad_json", "m", false));
    code["code"] = "whatever";
    EXPECT_FALSE(validator_->validate(ref("Error"), code).empty());
}
