// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/telemetry/protocol.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "webhmi/telemetry/frame.h"

namespace webhmi {
namespace telemetry {

namespace {

using Json = nlohmann::json;

// The longest "id" of a ping that is echoed, so that the answer is bounded by the question.
constexpr std::size_t kMaxIdChars = 64;

ClientMessage message(ClientMessageKind kind, std::string detail) {
    ClientMessage m;
    m.kind   = kind;
    m.detail = std::move(detail);
    return m;
}

}  // namespace

ClientMessage parse_client_message(std::string_view text) {
    const Json json = Json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (json.is_discarded()) {
        return message(ClientMessageKind::kBadJson, "the message is not valid JSON");
    }
    if (!json.is_object()) {
        return message(ClientMessageKind::kBadShape, "a message is a JSON object");
    }
    const auto version = json.find("v");
    if (version == json.end() || !version->is_number_unsigned()) {
        return message(ClientMessageKind::kBadShape,
                       "\"v\", the version, is an integer and is required");
    }
    if (version->get<std::uint64_t>() != static_cast<std::uint64_t>(kProtocolVersion)) {
        return message(ClientMessageKind::kUnsupportedVersion,
                       "this server speaks version " + std::to_string(kProtocolVersion));
    }
    const auto type = json.find("type");
    if (type == json.end() || !type->is_string()) {
        return message(ClientMessageKind::kBadShape, "\"type\" is a string and is required");
    }
    if (type->get<std::string>() != "ping") {
        return message(ClientMessageKind::kUnknownType,
                       "the only message a client sends is \"ping\"");
    }
    const auto id = json.find("id");
    if (id == json.end()) {
        return message(ClientMessageKind::kPing, "");
    }
    const bool short_string =
        id->is_string() && id->get_ref<const std::string&>().size() <= kMaxIdChars;
    if (!short_string && !id->is_number_integer()) {
        return message(ClientMessageKind::kBadShape,
                       "\"id\" is an integer or a string of at most 64 characters");
    }
    return message(ClientMessageKind::kPing, id->dump());
}

std::string make_pong(const std::string& id_json) {
    std::string out = R"({"v":)" + std::to_string(kProtocolVersion) + R"(,"type":"pong")";
    if (!id_json.empty()) {
        out += ",\"id\":" + id_json;
    }
    out += "}";
    return out;
}

std::string make_error(std::string_view code, std::string_view message, bool list_versions) {
    // The text is escaped by the JSON library (and a byte that is not UTF-8 is replaced, not an
    // error), and the keys are in the order of every other message.
    const auto quoted = [](std::string_view text) {
        return Json(std::string(text)).dump(-1, ' ', false, Json::error_handler_t::replace);
    };
    std::string out = R"({"v":)" + std::to_string(kProtocolVersion) + R"(,"type":"error")";
    out += ",\"code\":" + quoted(code);
    out += ",\"message\":" + quoted(message);
    if (list_versions) {
        out += ",\"supported\":[" + std::to_string(kProtocolVersion) + "]";
    }
    out += "}";
    return out;
}

}  // namespace telemetry
}  // namespace webhmi
