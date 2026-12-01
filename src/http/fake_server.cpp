// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/fake_server.h"

#include <cstdint>
#include <string>
#include <utility>

#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

namespace {
constexpr std::uint16_t kStandInPort = 65000;
}

bool FakeHttpServer::start(const ServerConfig& config, Dispatcher dispatcher, std::string* error) {
    if (running_) {
        if (error != nullptr) {
            *error = "already running";
        }
        return false;
    }
    if (!dispatcher) {
        if (error != nullptr) {
            *error = "no dispatcher";
        }
        return false;
    }
    config_     = config;
    dispatcher_ = std::move(dispatcher);
    port_       = config.port != 0 ? config.port : kStandInPort;
    running_    = true;
    return true;
}

void FakeHttpServer::stop() {
    running_ = false;
}

Response FakeHttpServer::handle(const Request& request) const {
    if (!running_) {
        return Response::error(503, "unavailable", "the server is not running");
    }
    if (request.body.size() > config_.max_body_bytes) {
        return Response::error(413, "payload_too_large", "the request body is too large");
    }
    return dispatcher_(request);
}

}  // namespace http
}  // namespace webhmi
