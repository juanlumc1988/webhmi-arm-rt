// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// IHttpServer on top of cpp-httplib (MIT, header-only). The first adapter, and
// the default until the spike of E5 compares it with the others.
//
// What it adds to the library: the thread pool is sized from ServerConfig, with
// a bounded queue of waiting connections; the timeouts and the body limit come
// from the configuration; every request reaches the dispatcher with its path
// still percent-encoded, as the router expects; and every error, including the
// ones cpp-httplib produces itself (a body that is too large, a URI that is too
// long), is answered with this project's JSON error body.
//
// Limits that are the library's, and that a deployment in front of untrusted
// clients has to take into account:
//
//   * A connection holds a worker thread while it is being served, and while it
//     waits for its next request on a kept-alive connection, up to the idle
//     timeout. As many slow or idle connections as there are threads leave
//     none for anyone else. The timeouts bound how long, but do not prevent it:
//     a limit per client belongs in front of the server, or in E3.4 and E6.
//   * Connections beyond what the pool and its queue can hold are closed
//     without an answer.
//   * A path longer than 256 characters is refused with 414. The library routes
//     with std::regex, which needs stack in proportion to the length, and a
//     longer path could overflow a small thread stack (128 KB with musl).
//   * It speaks plain HTTP. TLS is a separate decision (E6, D8).

#ifndef WEBHMI_HTTP_HTTPLIB_SERVER_H
#define WEBHMI_HTTP_HTTPLIB_SERVER_H

#include <cstdint>
#include <memory>
#include <string>

#include "webhmi/http/server.h"

namespace webhmi {
namespace http {

class HttplibServer final : public IHttpServer {
public:
    HttplibServer();
    ~HttplibServer() override;  // stops the server if it is running

    bool start(const ServerConfig& config, Dispatcher dispatcher, std::string* error) override;
    void stop() override;
    bool running() const override;
    std::uint16_t port() const override;

    // WebSocket (docs/adr/0007). A connection is served by the thread of the pool that took its
    // upgrade, which reads and writes in turns: it reads with a short timeout
    // (ServerConfig::ws_drain_interval_ms) and writes what has been queued each time it comes
    // round. The pool has `threads` for requests and grows by `max_websockets` for the connections.
    // The library's own heartbeat (a thread per connection) is off: a peer that vanished is found
    // by TCP keepalive (set on every connection) and by the write timeout.
    bool set_websocket(const std::string& path, const std::shared_ptr<IWsHandler>& handler,
                       std::string* error) override;
    WsServerStats ws_stats() const override;

private:
    struct Impl;  // holds the library's types, so its header stays out of this one
    std::unique_ptr<Impl> impl_;
    std::string ws_path_;
    std::shared_ptr<IWsHandler> ws_handler_;
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_HTTPLIB_SERVER_H
