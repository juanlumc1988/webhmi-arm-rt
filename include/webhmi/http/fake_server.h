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
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "webhmi/http/server.h"
#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"
#include "webhmi/http/ws_support.h"

namespace webhmi {
namespace http {

class FakeWsConnection;  // the server's side of a connection of the fake, in fake_server.cpp

// The client's side of a connection of the fake: what a browser would do, with no socket. Calls
// into the handler happen on the caller's thread, so a test sees the effect when the call returns.
class FakeWsClient {
public:
    explicit FakeWsClient(std::shared_ptr<FakeWsConnection> connection);
    ~FakeWsClient();
    FakeWsClient(const FakeWsClient&)            = delete;
    FakeWsClient& operator=(const FakeWsClient&) = delete;

    // The server has not ended the connection and the client has not closed it.
    bool open() const;

    // A text message from the client. False once the connection has ended.
    bool send_text(std::string_view text);
    // A message that is not text: the connection is ended with 1003, as a server does.
    void send_binary();
    // The next message the server wrote, if there is one.
    bool take(std::string* out);
    // The client closes, with a code and reason as a browser would. The handler's on_close follows.
    void close(std::uint16_t code, std::string_view reason);

    // What the server ended the connection with, once it has (close() of the connection, a limit,
    // the server stopping); false until then.
    bool closed_by_server(std::uint16_t* code, std::string* reason) const;

private:
    std::shared_ptr<FakeWsConnection> connection_;
};

class FakeHttpServer : public IHttpServer {
public:
    FakeHttpServer();
    ~FakeHttpServer() override;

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

    // ---- WebSocket: the handler is set as on a real server, and a test plays the client.

    bool set_websocket(const std::string& path, const std::shared_ptr<IWsHandler>& handler,
                       std::string* error) override;
    WsServerStats ws_stats() const override;

    struct WsConnect {
        std::shared_ptr<FakeWsClient> client;  // null if the upgrade was refused
        Response refusal;                      // what a real server would have answered
    };
    // The upgrade request as a real server treats it: refused if the server is not running (503),
    // the path is not the endpoint's (404), the handler refuses it, or the connections admitted are
    // open (503); otherwise the handler's on_open has run when this returns.
    WsConnect connect_websocket(const Request& request);

private:
    friend class FakeWsConnection;

    ServerConfig config_;
    Dispatcher dispatcher_;
    bool running_       = false;
    std::uint16_t port_ = 0;

    std::string ws_path_;
    std::shared_ptr<IWsHandler> ws_handler_;
    std::shared_ptr<WsGate> ws_gate_;
    mutable std::mutex ws_mutex_;
    std::vector<std::shared_ptr<FakeWsConnection>> ws_open_;  // under ws_mutex_
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_FAKE_SERVER_H
