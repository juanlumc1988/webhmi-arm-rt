// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/mongoose_server.h"

#include <mongoose.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

namespace {

// A head (the request line and the headers) larger than this is refused, so that a client that
// sends headers for ever does not make the process grow.
constexpr std::size_t kMaxHeadBytes = 16U * 1024U;

// How often the loop wakes when nothing happens: the latency of stop() and of the timeouts.
constexpr int kPollMs = 50;

// How long stop() lets the answers in progress be written before it closes what is left.
constexpr std::uint64_t kFlushMs = 2000;

// What is remembered of a connection, between the events of it.
struct Connection {
    std::uint64_t last_read_ms  = 0;  // the last bytes that came in
    std::uint64_t last_write_ms = 0;  // the last time the answer moved, or it was queued
    std::uint64_t last_idle_ms  = 0;  // since when nothing is going on
    std::size_t served          = 0;  // requests answered
    bool head_complete          = false;
};

}  // namespace

struct MongooseState {
    mg_mgr manager{};
    mg_connection* listener = nullptr;
    ServerConfig config;
    Dispatcher dispatcher;
    std::thread loop;
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> running{false};
    std::uint16_t port = 0;
    // Touched by the loop thread only.
    std::unordered_map<unsigned long, Connection> connections;
};

namespace {

std::string text_of(const mg_str& s) {
    return std::string(s.buf, s.len);
}

// Writes the answer. A header that came from the application cannot split the answer: the
// characters that end a line are dropped from names and values.
void send_response(mg_connection* c, const Response& response, bool head_only, bool close) {
    const auto clean = [](std::string_view in) {
        std::string out;
        out.reserve(in.size());
        for (const char ch : in) {
            if (ch != '\r' && ch != '\n') {
                out.push_back(ch);
            }
        }
        return out;
    };
    std::string head = "HTTP/1.1 " + std::to_string(response.status) + " " +
                       reason_phrase(response.status) + "\r\n";
    for (const auto& header : response.headers) {
        if (equals_ignore_case(header.first, "Content-Length") ||
            equals_ignore_case(header.first, "Connection") ||
            equals_ignore_case(header.first, "Transfer-Encoding")) {
            continue;  // these are ours to say
        }
        head += clean(header.first) + ": " + clean(header.second) + "\r\n";
    }
    head += "Content-Length: " + std::to_string(response.body.size()) + "\r\n";
    if (close) {
        head += "Connection: close\r\n";
    }
    head += "\r\n";
    mg_send(c, head.data(), head.size());
    if (!head_only && !response.body.empty()) {
        mg_send(c, response.body.data(), response.body.size());
    }
    if (close) {
        c->is_draining = 1;
    }
}

// Answers and ends the connection, for what is refused before it is read.
void refuse(mg_connection* c, const Response& response) {
    send_response(c, response, false, true);
    c->recv.len = 0;  // nothing more is read from it
}

std::string address_of(const mg_addr& a) {
    if (a.is_ip6) {
        return "";
    }
    return std::to_string(a.addr.ip[0]) + "." + std::to_string(a.addr.ip[1]) + "." +
           std::to_string(a.addr.ip[2]) + "." + std::to_string(a.addr.ip[3]);
}

bool translate(const mg_http_message& in, const mg_connection& c, Request* out, Response* failure) {
    Request r;
    if (!parse_method(text_of(in.method), &r.method)) {
        *failure = Response::error(501, "not_implemented", "that method is not supported");
        return false;
    }
    r.path = text_of(in.uri);
    if (in.query.len > 0 && !parse_query(std::string_view(in.query.buf, in.query.len), &r.query)) {
        *failure =
            Response::error(400, "bad_request", "the query is not correctly percent-encoded");
        return false;
    }
    for (std::size_t i = 0; i < MG_MAX_HTTP_HEADERS && in.headers[i].name.len > 0; ++i) {
        r.headers.emplace_back(text_of(in.headers[i].name), text_of(in.headers[i].value));
    }
    r.body           = text_of(in.body);
    r.remote_address = address_of(c.rem);
    *out             = std::move(r);
    return true;
}

bool wants_close(const mg_http_message& hm, const ServerConfig& config) {
    if (config.idle_timeout_ms == 0) {
        return true;  // no keep-alive was asked for
    }
    if (mg_strcasecmp(hm.proto, mg_str("HTTP/1.0")) == 0) {
        return true;
    }
    const mg_str* connection = mg_http_get_header(const_cast<mg_http_message*>(&hm), "Connection");
    return connection != nullptr && mg_strcasecmp(*connection, mg_str("close")) == 0;
}

void on_headers(MongooseState* s, mg_connection* c, mg_http_message* hm, Connection* state) {
    state->head_complete = true;
    if (mg_http_get_header(hm, "Transfer-Encoding") != nullptr) {
        refuse(c, Response::error(411, "length_required",
                                  "a request body must have a Content-Length: chunked bodies are "
                                  "not accepted"));
        return;
    }
    if (const mg_str* length = mg_http_get_header(hm, "Content-Length")) {
        // A length that is not a number does not get here: the library's parser closes such a
        // connection before it says that the headers are in. If one did, it would count as too
        // large.
        const std::string digits          = text_of(*length);
        char* end                         = nullptr;
        const unsigned long long declared = std::strtoull(digits.c_str(), &end, 10);
        if (end == digits.c_str() || *end != '\0' || declared > s->config.max_body_bytes) {
            refuse(c, Response::error(413, "payload_too_large",
                                      "the request body is larger than allowed"));
        }
    }
}

void on_message(MongooseState* s, mg_connection* c, mg_http_message* hm, Connection* state) {
    const std::uint64_t now = mg_millis();
    state->head_complete    = false;
    const bool close        = wants_close(*hm, s->config);
    const bool head_only    = hm->method.len == 4 && std::memcmp(hm->method.buf, "HEAD", 4) == 0;

    Request request;
    Response answer;
    if (hm->body.len > s->config.max_body_bytes) {
        answer =
            Response::error(413, "payload_too_large", "the request body is larger than allowed");
    } else if (translate(*hm, *c, &request, &answer)) {
        try {
            answer = s->dispatcher(request);
        } catch (...) {
            answer = Response::error(500, "internal_error", "the request could not be processed");
        }
    }
    send_response(c, answer, head_only, close);
    // The protocol marks a connection as "answering" while the handler of the message runs, and
    // goes on to the next request on it only once the handler says the answer is done, which
    // mg_http_reply() does and this, which writes the answer itself, has to.
    c->pfn_data = nullptr;
    ++state->served;
    state->last_write_ms = now;
    state->last_idle_ms  = now;
}

// The timeouts, checked on each turn of the loop for each connection.
void check_timeouts(MongooseState* s, mg_connection* c, Connection* state, std::uint64_t now) {
    const ServerConfig& config = s->config;
    if (c->send.len > 0) {
        if (now - state->last_write_ms > config.write_timeout_ms) {
            c->is_closing = 1;  // it does not take the answer
        }
        return;
    }
    if (c->recv.len > 0) {
        if (now - state->last_read_ms > config.read_timeout_ms) {
            c->is_closing = 1;  // a request that stopped half way
        }
        return;
    }
    // Nothing in either direction: the first request is waited for as long as a read, the next
    // ones for as long as a kept-alive connection may be idle.
    const std::uint64_t limit =
        state->served == 0 ? config.read_timeout_ms : config.idle_timeout_ms;
    if (now - state->last_idle_ms > limit) {
        c->is_closing = 1;
    }
}

void on_event(mg_connection* c, int ev, void* ev_data) {
    auto* s = static_cast<MongooseState*>(c->fn_data);
    if (s == nullptr || c->is_listening) {
        return;
    }
    const std::uint64_t now = mg_millis();
    switch (ev) {
    case MG_EV_ACCEPT: {
        if (s->connections.size() >= s->config.max_connections) {
            c->is_closing = 1;  // past the limit: closed at once, without being read
            return;
        }
        Connection state;
        state.last_read_ms = state.last_write_ms = state.last_idle_ms = now;
        s->connections[c->id]                                         = state;
        break;
    }
    case MG_EV_CLOSE:
        s->connections.erase(c->id);
        break;
    default:
        break;
    }
    const auto found = s->connections.find(c->id);
    if (found == s->connections.end()) {
        return;
    }
    Connection& state = found->second;
    switch (ev) {
    case MG_EV_READ:
        state.last_read_ms = state.last_idle_ms = now;
        if (!state.head_complete && c->recv.len > kMaxHeadBytes &&
            std::string_view(reinterpret_cast<const char*>(c->recv.buf), c->recv.len)
                    .find("\r\n\r\n") == std::string_view::npos) {
            refuse(c, Response::error(431, "headers_too_large",
                                      "the request head is larger than allowed"));
        }
        break;
    case MG_EV_WRITE:
        state.last_write_ms = now;
        break;
    case MG_EV_HTTP_HDRS:
        on_headers(s, c, static_cast<mg_http_message*>(ev_data), &state);
        break;
    case MG_EV_HTTP_MSG:
        if (!c->is_draining) {
            on_message(s, c, static_cast<mg_http_message*>(ev_data), &state);
        }
        break;
    case MG_EV_POLL:
        if (!c->is_closing && !c->is_draining) {
            check_timeouts(s, c, &state, now);
        }
        break;
    default:
        break;
    }
}

// The loop: serves until it is asked to stop, then closes the listener, lets the answers in
// progress be written (for a little while) and frees everything.
void run_loop(MongooseState* s) {
    while (!s->stop_requested.load()) {
        mg_mgr_poll(&s->manager, kPollMs);
    }
    if (s->listener != nullptr) {
        s->listener->is_closing = 1;
    }
    const std::uint64_t until = mg_millis() + kFlushMs;
    for (;;) {
        mg_mgr_poll(&s->manager, 10);
        bool pending = false;
        for (mg_connection* c = s->manager.conns; c != nullptr; c = c->next) {
            if (!c->is_listening && c->send.len > 0) {
                pending = true;
            }
        }
        if (!pending || mg_millis() > until) {
            break;
        }
    }
    mg_mgr_free(&s->manager);
    s->running = false;
}

}  // namespace

MongooseServer::MongooseServer() = default;

MongooseServer::~MongooseServer() {
    stop();
}

bool MongooseServer::start(const ServerConfig& config, Dispatcher dispatcher, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    if (state_ != nullptr) {
        return fail("already running");
    }
    if (!dispatcher) {
        return fail("no dispatcher");
    }
    if (config.threads == 0) {
        return fail("at least one thread is needed");
    }
    if (config.max_connections < config.threads) {
        return fail("max_connections (" + std::to_string(config.max_connections) +
                    ") is less than the threads (" + std::to_string(config.threads) +
                    "): not every thread could have a connection");
    }

    auto state        = std::make_unique<MongooseState>();
    state->config     = config;
    state->dispatcher = std::move(dispatcher);
    mg_mgr_init(&state->manager);
    const std::string url = "http://" + config.host + ":" + std::to_string(config.port);
    state->listener       = mg_http_listen(&state->manager, url.c_str(), on_event, state.get());
    if (state->listener == nullptr) {
        mg_mgr_free(&state->manager);
        return fail("cannot listen on " + config.host + ":" + std::to_string(config.port) +
                    " (the address is invalid, or the port is taken or not permitted)");
    }
    state->port        = mg_ntohs(state->listener->loc.port);
    state->running     = true;
    MongooseState* raw = state.get();
    try {
        state->loop = std::thread([raw] { run_loop(raw); });
    } catch (const std::exception& e) {
        mg_mgr_free(&state->manager);
        return fail(std::string("cannot create the thread of the event loop: ") + e.what() +
                    " (the process may be limited in memory or in tasks)");
    }
    state_ = std::move(state);
    return true;
}

void MongooseServer::stop() {
    if (state_ == nullptr) {
        return;
    }
    state_->stop_requested = true;
    if (state_->loop.joinable()) {
        state_->loop.join();
    }
    state_.reset();
}

bool MongooseServer::running() const {
    return state_ != nullptr && state_->running.load();
}

std::uint16_t MongooseServer::port() const {
    return state_ != nullptr ? state_->port : 0;
}

}  // namespace http
}  // namespace webhmi
