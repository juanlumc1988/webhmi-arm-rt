// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// IHttpServer on top of Mongoose (Cesanta), for the comparison of the server spike (E5.3,
// docs/adr/0005). Opt-in and off by default: -DWEBHMI_WITH_MONGOOSE=ON fetches the library at
// configure time, pinned by tag and commit, and never vendors it.
//
// THE LICENCE. Mongoose is GPL-2.0-only or commercial. This adapter is Apache-2.0, as the rest of
// the project, but an executable that links Mongoose is a derivative work of it, which can only be
// distributed under the GPL (and the GPL-2.0-only is not compatible with Apache-2.0 software in the
// same binary) or with a commercial licence from Cesanta. That is the reason it is not the default,
// and the reason it is not in the product's build: it is here to be measured. D1 in the roadmap.
//
// HOW IT SERVES. One thread runs the event loop, and every request is handled in it, in order: a
// dispatcher that blocks, blocks the server. That is why `threads` is only checked, and is not the
// number of threads: requests are served one at a time, which is never more than `threads` asked
// for. The dispatchers of this project answer from memory in microseconds; one that waits on
// something does not belong behind this adapter. What it gives in exchange is no thread per
// connection: a connection costs its buffers and a small structure, and WebSocket connections would
// cost the same.
//
// What it does differently from the cpp-httplib adapter, besides the threads:
//
//   * A request with "Transfer-Encoding: chunked" is refused with 411: the body would have to be
//     buffered whole before its size could be limited. A body with a Content-Length above
//     `max_body_bytes` is refused with 413 as soon as the headers are in, before it is read.
//   * A request head larger than 16 KiB is refused with 431, and a path is not limited in length
//     (the cpp-httplib adapter refuses one over 256 characters: its router uses std::regex).
//   * Timeouts are checked every 50 ms: a client that sends nothing, or sends a request in pieces
//     too slowly, or does not take the answer, is disconnected.
//   * It speaks plain HTTP and IPv4. Mongoose ignores SIGPIPE in the whole process.

#ifndef WEBHMI_HTTP_MONGOOSE_SERVER_H
#define WEBHMI_HTTP_MONGOOSE_SERVER_H

#include <cstdint>
#include <memory>
#include <string>

#include "webhmi/http/server.h"

namespace webhmi {
namespace http {

struct MongooseState;  // holds the library's types, so its header stays out of this one

class MongooseServer final : public IHttpServer {
public:
    MongooseServer();
    ~MongooseServer() override;  // stops the server if it is running

    bool start(const ServerConfig& config, Dispatcher dispatcher, std::string* error) override;
    void stop() override;
    bool running() const override;
    std::uint16_t port() const override;

private:
    std::unique_ptr<MongooseState> state_;
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_MONGOOSE_SERVER_H
