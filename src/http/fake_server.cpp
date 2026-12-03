// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/fake_server.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "webhmi/http/server.h"
#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"
#include "webhmi/http/ws_support.h"

namespace webhmi {
namespace http {

namespace {
constexpr std::uint16_t kStandInPort = 65000;
}

// The server's side of one connection of the fake. What a real adapter does with a thread and a
// socket, this does with the caller's thread: the calls into the handler are made by whoever calls
// the client, and are never nested (a close() from inside a callback is delivered when the callback
// returns), which is the order the real ones keep.
class FakeWsConnection final : public IWsConnection,
                               public std::enable_shared_from_this<FakeWsConnection> {
public:
    FakeWsConnection(std::uint64_t id, std::string remote, std::uint64_t session,
                     const WsOutbox::Limits& limits, std::size_t max_message_bytes,
                     const std::shared_ptr<IWsHandler>& handler, std::shared_ptr<WsGate> gate)
        : id_(id), remote_(std::move(remote)), session_(session), outbox_(limits),
          max_message_bytes_(max_message_bytes), handler_(handler), gate_(std::move(gate)) {}

    // ---- IWsConnection
    std::uint64_t id() const override { return id_; }
    std::string remote_address() const override { return remote_; }
    std::uint64_t session() const override { return session_; }
    bool open() const override {
        const std::lock_guard<std::mutex> lock(state_mutex_);
        return !closing_;
    }
    WsSend send(std::string_view text) override { return outbox_.push(text); }
    WsSend send_latest(std::string_view text) override { return outbox_.push_latest(text); }
    void close(std::uint16_t code, std::string_view reason) override {
        end(code, reason, /*by_server=*/true);
    }
    WsConnectionStats stats() const override { return outbox_.stats(); }

    // ---- what the server does with it
    void opened() {
        run([this] {
            if (const std::shared_ptr<IWsHandler> handler = handler_.lock()) {
                handler->on_open(shared_from_this());
            }
        });
    }

    // From the client.
    bool text_from_client(std::string_view text) {
        if (!open()) {
            return false;
        }
        if (text.size() > max_message_bytes_) {
            end(ws_close::kTooBig, "message too big", true);
            return false;
        }
        if (!is_valid_utf8(text)) {
            end(ws_close::kInvalidPayload, "invalid UTF-8", true);
            return false;
        }
        outbox_.note_received();
        run([this, text] {
            if (const std::shared_ptr<IWsHandler> handler = handler_.lock()) {
                handler->on_text(*this, text);
            }
        });
        return true;
    }
    void binary_from_client() { end(ws_close::kUnsupportedData, "only text is spoken", true); }
    void closed_by_client(std::uint16_t code, std::string_view reason) {
        end(code, reason, /*by_server=*/false);
    }
    // What a connection's thread does for a real server: the message is written to the peer.
    bool take(std::string* out) {
        if (!outbox_.pop(out)) {
            return false;
        }
        outbox_.note_sent(out->size());
        return true;
    }
    bool closed_by_server(std::uint16_t* code, std::string* reason) const {
        const std::lock_guard<std::mutex> lock(state_mutex_);
        if (!closing_ || !by_server_) {
            return false;
        }
        *code   = code_;
        *reason = reason_;
        return true;
    }
    bool ended() const {
        const std::lock_guard<std::mutex> lock(state_mutex_);
        return delivered_;
    }

private:
    // Runs a callback of the handler. A handler that throws ends the connection, as the real one.
    void run(const std::function<void()>& callback) {
        const std::lock_guard<std::recursive_mutex> lock(callback_mutex_);
        ++depth_;
        bool failed = false;
        try {
            callback();
        } catch (...) {
            failed = true;
        }
        --depth_;
        if (failed) {
            end_locked(ws_close::kInternalError, "internal error", true);
        } else {
            deliver_close();
        }
    }

    void end(std::uint16_t code, std::string_view reason, bool by_server) {
        const std::lock_guard<std::recursive_mutex> lock(callback_mutex_);
        end_locked(code, reason, by_server);
    }

    // Under callback_mutex_.
    void end_locked(std::uint16_t code, std::string_view reason, bool by_server) {
        {
            const std::lock_guard<std::mutex> lock(state_mutex_);
            if (closing_) {
                return;  // the first counts
            }
            closing_   = true;
            by_server_ = by_server;
            code_      = code;
            reason_.assign(reason.data(), reason.size());
        }
        outbox_.close();
        deliver_close();
    }

    // Under callback_mutex_; on_close once, and not from inside another callback.
    void deliver_close() {
        std::uint16_t code;
        std::string reason;
        {
            const std::lock_guard<std::mutex> lock(state_mutex_);
            if (!closing_ || delivered_ || depth_ > 0) {
                return;
            }
            delivered_ = true;
            code       = code_;
            reason     = reason_;
        }
        try {
            if (const std::shared_ptr<IWsHandler> handler = handler_.lock()) {
                handler->on_close(*this, code, reason);
            }
        } catch (...) {  // NOLINT(bugprone-empty-catch): the connection is over whatever it thinks
        }
        gate_->leave();
    }

    const std::uint64_t id_;
    const std::string remote_;
    const std::uint64_t session_;
    WsOutbox outbox_;
    const std::size_t max_message_bytes_;
    // Not owned: the server owns its handler, and a handler that keeps its connections (the
    // telemetry hub, a test's recorder) would otherwise be kept alive by them in a cycle that
    // nothing breaks.
    const std::weak_ptr<IWsHandler> handler_;
    const std::shared_ptr<WsGate> gate_;

    std::recursive_mutex callback_mutex_;  // one callback at a time, and none inside another
    int depth_ = 0;                        // under callback_mutex_

    mutable std::mutex state_mutex_;
    bool closing_       = false;
    bool by_server_     = false;
    bool delivered_     = false;
    std::uint16_t code_ = 0;
    std::string reason_;
};

FakeWsClient::FakeWsClient(std::shared_ptr<FakeWsConnection> connection)
    : connection_(std::move(connection)) {}

FakeWsClient::~FakeWsClient() = default;

bool FakeWsClient::open() const {
    return connection_->open();
}

bool FakeWsClient::send_text(std::string_view text) {
    return connection_->text_from_client(text);
}

void FakeWsClient::send_binary() {
    connection_->binary_from_client();
}

bool FakeWsClient::take(std::string* out) {
    return connection_->take(out);
}

void FakeWsClient::close(std::uint16_t code, std::string_view reason) {
    connection_->closed_by_client(code, reason);
}

bool FakeWsClient::closed_by_server(std::uint16_t* code, std::string* reason) const {
    return connection_->closed_by_server(code, reason);
}

FakeHttpServer::FakeHttpServer() = default;

FakeHttpServer::~FakeHttpServer() {
    FakeHttpServer::stop();
}

bool FakeHttpServer::start(const ServerConfig& config, Dispatcher dispatcher, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    if (running_) {
        return fail("already running");
    }
    if (!dispatcher) {
        return fail("no dispatcher");
    }
    if (ws_handler_ && config.max_websockets == 0) {
        return fail("a WebSocket endpoint needs max_websockets above 0");
    }
    config_     = config;
    dispatcher_ = std::move(dispatcher);
    port_       = config.port != 0 ? config.port : kStandInPort;
    ws_gate_    = std::make_shared<WsGate>(config.max_websockets);
    running_    = true;
    return true;
}

void FakeHttpServer::stop() {
    std::vector<std::shared_ptr<FakeWsConnection>> open;
    {
        const std::lock_guard<std::mutex> lock(ws_mutex_);
        running_ = false;
        open.swap(ws_open_);
    }
    for (const std::shared_ptr<FakeWsConnection>& connection : open) {
        connection->close(ws_close::kGoingAway, "server stopping");
    }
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

bool FakeHttpServer::set_websocket(const std::string& path,
                                   const std::shared_ptr<IWsHandler>& handler, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    if (running_) {
        return fail("the WebSocket endpoint is set while the server is stopped");
    }
    if (!handler) {
        ws_path_.clear();
        ws_handler_.reset();
        return true;
    }
    if (path.empty() || path.front() != '/') {
        return fail("the WebSocket path is not an absolute path");
    }
    ws_path_    = path;
    ws_handler_ = handler;
    return true;
}

WsServerStats FakeHttpServer::ws_stats() const {
    return ws_gate_ ? ws_gate_->stats() : WsServerStats();
}

FakeHttpServer::WsConnect FakeHttpServer::connect_websocket(const Request& request) {
    WsConnect result;
    if (!running_) {
        result.refusal = Response::error(503, "unavailable", "the server is not running");
        return result;
    }
    if (!ws_handler_ || request.path != ws_path_) {
        result.refusal = Response::error(404, "not_found", "there is no WebSocket here");
        return result;
    }
    const WsAdmission admission = ws_handler_->admit(request);
    if (!admission.accept) {
        ws_gate_->note_refused_by_app();
        result.refusal = admission.refusal;
        return result;
    }
    if (!ws_gate_->enter()) {
        ws_gate_->note_refused_by_cap();
        result.refusal = Response::error(503, "unavailable", "too many WebSocket connections");
        result.refusal.set_header("Retry-After", "1");
        return result;
    }
    WsOutbox::Limits limits;
    limits.max_message_bytes = config_.ws_max_send_bytes;
    limits.max_queue_bytes   = config_.ws_max_queue_bytes;
    const auto connection    = std::make_shared<FakeWsConnection>(
        ws_gate_->next_id(), request.remote_address, admission.session, limits,
        config_.ws_max_message_bytes, ws_handler_, ws_gate_);
    {
        const std::lock_guard<std::mutex> lock(ws_mutex_);
        ws_open_.erase(
            std::remove_if(ws_open_.begin(), ws_open_.end(),
                           [](const std::shared_ptr<FakeWsConnection>& c) { return c->ended(); }),
            ws_open_.end());
        ws_open_.push_back(connection);
    }
    connection->opened();
    result.client = std::make_shared<FakeWsClient>(connection);
    return result;
}

}  // namespace http
}  // namespace webhmi
