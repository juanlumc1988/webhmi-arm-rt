// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// An IHttpServer with no network. start() records the dispatcher, and handle()
// plays a request through it as a real server would. Tests of the application
// run against this, so that they exercise the wiring (config, dispatcher,
// routes) and none of the sockets.

#ifndef WEBHMI_HTTP_FAKE_SERVER_H
#define WEBHMI_HTTP_FAKE_SERVER_H

#include <cstdint>
#include <string>

#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

class FakeHttpServer : public IHttpServer {
public:
    bool start(const ServerConfig& config, Dispatcher dispatcher, std::string* error) override;
    void stop() override;
    bool running() const override { return running_; }

    // The configured port, or a fixed stand-in if it was 0 (there is no real
    // listening socket to ask).
    std::uint16_t port() const override { return port_; }

    // Passes `request` to the dispatcher, applying the one limit a server
    // enforces before the dispatcher: the body size. Answers 503 if the server
    // is not running, as a connection would be refused.
    Response handle(const Request& request) const;

    const ServerConfig& config() const { return config_; }

private:
    ServerConfig config_;
    Dispatcher dispatcher_;
    bool running_       = false;
    std::uint16_t port_ = 0;
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_FAKE_SERVER_H
