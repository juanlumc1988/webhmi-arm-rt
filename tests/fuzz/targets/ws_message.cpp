// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What a WebSocket client may send: text that has to be UTF-8, and a message that has to be one
// of ours. Whatever it is, the answer to it is JSON that can be sent back.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "fuzz_input.h"
#include "webhmi/http/ws_support.h"
#include "webhmi/telemetry/protocol.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    namespace telemetry = webhmi::telemetry;
    const std::string_view text(reinterpret_cast<const char*>(data), size);

    const bool utf8 = webhmi::http::is_valid_utf8(text);
    if (!utf8) {
        return 0;  // the server closes the connection with 1007 before it looks at the message
    }
    const telemetry::ClientMessage message = telemetry::parse_client_message(text);
    switch (message.kind) {
    case telemetry::ClientMessageKind::kPing: {
        const std::string pong = telemetry::make_pong(message.detail);
        FUZZ_CHECK(!pong.empty() && pong.front() == '{' && pong.back() == '}');
        FUZZ_CHECK(webhmi::http::is_valid_utf8(pong));
        break;
    }
    default: {
        const std::string error = telemetry::make_error(
            "bad_message", message.detail,
            message.kind == telemetry::ClientMessageKind::kUnsupportedVersion);
        FUZZ_CHECK(!error.empty() && error.front() == '{' && error.back() == '}');
        FUZZ_CHECK(webhmi::http::is_valid_utf8(error));
        break;
    }
    }
    return 0;
}
