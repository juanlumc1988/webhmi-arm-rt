// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The body of a command, as POST /api/v1/commands reads it, over an RT side that is up. Whatever
// the bytes are, the answer is 202 or 400 (413 if they are more than a command can be), and a
// command is queued exactly when the answer is 202 and is one the contract of the bridge accepts:
// nothing the page sends gets to the RT side without passing validate_command.

#include <cstddef>
#include <cstdint>

#include "fuzz_input.h"
#include "webhmi/api/bridge_reader.h"
#include "webhmi/api/command_routes.h"
#include "webhmi/api/fake_bridge.h"
#include "webhmi/bridge/command_channel.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace webhmi;  // NOLINT(google-build-using-namespace)
    api::FakeBridge bridge;
    api::BridgeSnapshot live;
    live.connected           = true;
    live.has_status          = true;
    live.read_at_ns          = 1000000000ULL;
    live.status.timestamp_ns = live.read_at_ns;
    bridge.set(live);
    http::Router router;
    FUZZ_CHECK(api::register_command_routes(&router, &bridge, &bridge, api::CommandRoutesConfig(),
                                            nullptr));

    http::Request request;
    request.method = http::Method::kPost;
    request.path   = "/api/v1/commands";
    request.body.assign(reinterpret_cast<const char*>(data), size);
    const http::Response r = router.dispatch(request);

    const auto sent = bridge.sent_commands();
    if (size > api::kMaxCommandBody) {
        FUZZ_CHECK(r.status == 413);
        FUZZ_CHECK(sent.empty());
        return 0;
    }
    FUZZ_CHECK(r.status == 202 || r.status == 400);
    if (r.status == 400) {
        FUZZ_CHECK(sent.empty());
        return 0;
    }
    FUZZ_CHECK(sent.size() == 1);
    bridge::Command command = {};
    command.id              = sent[0].id;
    command.type            = static_cast<std::uint16_t>(sent[0].type);
    command.argument        = sent[0].argument;
    FUZZ_CHECK(bridge::validate_command(command) == bridge::CommandStatus::kValid);
    return 0;
}
