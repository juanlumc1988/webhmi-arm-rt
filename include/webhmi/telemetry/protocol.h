// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What a client may say on the telemetry WebSocket, and what the server answers that is not
// telemetry (E4.4, docs/api/telemetry-websocket.md). Every message is a JSON object with the
// version of the protocol in "v" and its kind in "type".
//
//   client -> server   {"v":1,"type":"ping","id":<string or integer, optional>}
//   server -> client   {"v":1,"type":"pong","id":<the same>}
//                      {"v":1,"type":"error","code":"...","message":"..."}
//                      the telemetry frames of frame.h
//
// The parser takes what a stranger sent, so it refuses by kind and never throws: a message is bad
// JSON, or JSON that is not a message of the protocol, or of a version this server does not speak,
// or of a type it does not know, or a ping.

#ifndef WEBHMI_TELEMETRY_PROTOCOL_H
#define WEBHMI_TELEMETRY_PROTOCOL_H

#include <cstdint>
#include <string>
#include <string_view>

namespace webhmi {
namespace telemetry {

enum class ClientMessageKind {
    kPing,
    kBadJson,   // not JSON at all
    kBadShape,  // JSON, but not a message: not an object, no "v" or "type" of the right kind
    kUnsupportedVersion,  // a "v" that is not one this server speaks
    kUnknownType,         // a message of this version whose "type" is not known
};

struct ClientMessage {
    ClientMessageKind kind = ClientMessageKind::kBadJson;
    // For a ping, the "id" it carried as JSON text ("" if it had none), to be echoed. For the
    // others, what is wrong, as a sentence for the error message.
    std::string detail;
};

ClientMessage parse_client_message(std::string_view text);

// {"v":1,"type":"pong"} with the id of the ping, if it had one.
std::string make_pong(const std::string& id_json);

// {"v":1,"type":"error","code":...,"message":...}. With `list_versions`, also "supported":[1].
std::string make_error(std::string_view code, std::string_view message, bool list_versions);

}  // namespace telemetry
}  // namespace webhmi

#endif  // WEBHMI_TELEMETRY_PROTOCOL_H
