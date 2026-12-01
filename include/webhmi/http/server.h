// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What the application needs from an HTTP server, and no more: listen, hand each
// request to a function, send back what it returns, stop. Which library does the
// listening is a choice the rest of the code does not see; the spike of E5
// compares several behind this interface.

#ifndef WEBHMI_HTTP_SERVER_H
#define WEBHMI_HTTP_SERVER_H

#include <cstdint>
#include <functional>
#include <string>

#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

// Answers one request. May be called from several threads at once.
using Dispatcher = std::function<Response(const Request&)>;

struct ServerConfig {
    std::string host   = "127.0.0.1";  // the loopback by default: nothing is exposed unasked
    std::uint16_t port = 8080;         // 0: any free port, readable with port() after start

    // How many requests are served at once. The server may use more threads
    // internally, but never runs more than this many handlers concurrently.
    std::uint32_t threads = 2;

    // The connections held at once: being served, and accepted and waiting for a thread.
    // A connection past this is closed as soon as it is accepted, without being read, so
    // that a burst of clients cannot make the process grow, and so that the number is a
    // setting that can be tested and not a side effect of the size of a queue. At least
    // `threads`; start() refuses less.
    std::uint32_t max_connections = 64;

    // Per-connection limits against a client that is slow or malicious.
    std::uint32_t read_timeout_ms  = 5000;  // waiting for the client's bytes
    std::uint32_t write_timeout_ms = 5000;  // waiting for the client to take ours
    // A keep-alive connection with no request. 0 closes the connection after each
    // response. A server may count this in coarser units than milliseconds (the
    // cpp-httplib adapter in whole seconds, rounded up), but never below what was
    // asked for.
    std::uint32_t idle_timeout_ms = 5000;

    // Larger request bodies are refused with 413 before they reach the dispatcher.
    std::uint64_t max_body_bytes = 64ULL * 1024ULL;
};

class IHttpServer {
public:
    IHttpServer()                              = default;
    IHttpServer(const IHttpServer&)            = delete;
    IHttpServer& operator=(const IHttpServer&) = delete;
    virtual ~IHttpServer()                     = default;

    // Starts listening and returns once it is. Requests are then served on the
    // server's own threads, each handed to `dispatcher`. Returns false, with a
    // reason in `*error` if given, if it cannot listen (the port is taken, the
    // address is invalid) or the server is already running.
    virtual bool start(const ServerConfig& config, Dispatcher dispatcher, std::string* error) = 0;

    // Stops accepting, lets the requests in progress finish, and returns. Safe
    // to call when not running, and more than once.
    virtual void stop() = 0;

    virtual bool running() const = 0;

    // The port actually listened on: useful when the configuration said 0.
    virtual std::uint16_t port() const = 0;
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_SERVER_H
