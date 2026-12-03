// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/httplib_server.h"

#include <httplib.h>
#include <netinet/in.h>   // IWYU pragma: keep
#include <netinet/tcp.h>  // IWYU pragma: keep
#include <sys/socket.h>   // IWYU pragma: keep

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "webhmi/http/server.h"
#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"
#include "webhmi/http/ws_support.h"

namespace webhmi {
namespace http {

namespace {

// The longest path (as the library decodes it) that is passed on. The library's
// own routing refuses to match a path longer than this, and what it does then is
// answer 404; refusing it first lets the answer say what is wrong. The assertion
// is there so that a different value in a newer version is noticed.
constexpr std::size_t kMaxPathChars = 256;
static_assert(CPPHTTPLIB_REGEX_ROUTE_PATH_MAX_LENGTH == kMaxPathChars,
              "cpp-httplib changed the longest path its regex routes accept; review the adapter");

// When a connection that says nothing is probed, and how often, and how many probes go
// unanswered before it is dropped: about 30 s for a peer that is gone.
constexpr int kKeepAliveIdleSeconds  = 15;
constexpr int kKeepAliveProbeSeconds = 5;
constexpr int kKeepAliveProbes       = 3;

// How long start() waits for the listening thread before giving up.
constexpr std::chrono::seconds kStartTimeout{5};

// Replaces the library's request by ours. The raw target is used, not the
// library's `path`, which it has already percent-decoded: the router must see
// the encoded path, so that an encoded slash stays inside a parameter and
// nothing is decoded twice. False if the request cannot be expressed (an
// unsupported method, a query that is not correctly encoded); `*failure` then
// holds the answer to send.
bool translate(const httplib::Request& in, Request* out, Response* failure) {
    Request r;
    if (!parse_method(in.method, &r.method)) {
        *failure = Response::error(501, "not_implemented", "that method is not supported");
        return false;
    }
    const std::size_t question = in.target.find('?');
    r.path                     = in.target.substr(0, question);
    if (question != std::string::npos &&
        !parse_query(std::string_view(in.target).substr(question + 1), &r.query)) {
        *failure =
            Response::error(400, "bad_request", "the query is not correctly percent-encoded");
        return false;
    }
    r.headers.reserve(in.headers.size());
    for (const auto& h : in.headers) {
        r.headers.emplace_back(h.first, h.second);
    }
    r.body           = in.body;
    r.remote_address = in.remote_addr;
    *out             = std::move(r);
    return true;
}

void fill(const Response& in, httplib::Response* out) {
    out->status = in.status;
    for (const auto& h : in.headers) {
        out->set_header(h.first, h.second);
    }
    out->body = in.body;
}

// The threads that serve, with a cap on the connections held. The library's own pool bounds
// only how many wait for a thread, which makes the number of connections it takes the
// number of threads plus the size of a queue; this one counts the connections themselves,
// from the moment one is accepted until it is closed, so that the configured number is the
// number: the next one is refused, and the library closes it.
class CappedPool final : public httplib::TaskQueue {
public:
    // `threads` always, and up to `max_threads` while there are connections waiting for one.
    CappedPool(std::size_t threads, std::size_t max_threads, std::size_t max_connections)
        : pool_(threads, max_threads), max_connections_(max_connections) {}

    bool enqueue(std::function<void()> serve) override {
        if (open_.fetch_add(1) >= max_connections_) {
            open_.fetch_sub(1);
            return false;
        }
        const bool queued = pool_.enqueue([this, serve = std::move(serve)] {
            serve();
            open_.fetch_sub(1);
        });
        if (!queued) {
            open_.fetch_sub(1);
        }
        return queued;
    }

    // Joins the threads even if the library never took the pool over (it was made, and then the
    // listening thread could not be). A joinable std::thread destroyed ends the process.
    ~CappedPool() override { pool_.shutdown(); }

    void shutdown() override { pool_.shutdown(); }

private:
    httplib::ThreadPool pool_;  // unbounded queue: the cap above bounds it; may grow to max_threads
    const std::size_t max_connections_;
    std::atomic<std::size_t> open_{0};
};

// What the library is given when it asks for a queue of tasks, which it then owns and deletes: a
// queue that does nothing but pass on to the pool, which the server keeps. So that the pool is
// made, and the threads are joined, where the server can see to it (see start()).
class BorrowedQueue final : public httplib::TaskQueue {
public:
    explicit BorrowedQueue(CappedPool* pool) : pool_(pool) {}
    bool enqueue(std::function<void()> serve) override { return pool_->enqueue(std::move(serve)); }
    void shutdown() override { pool_->shutdown(); }

private:
    CappedPool* pool_;
};

// How a connection of WebSocket ends when no Close tells why: the peer went away.
constexpr std::uint16_t kCodeAbnormal = ws_close::kAbnormal;

// The application's handle on one connection, kept by whoever holds it. The thread that serves the
// connection (serve_websocket) is the only one that touches the socket: the others put messages in
// the outbox, and ask it to close, and it does the writing in its own turns.
class HttplibWsConnection final : public IWsConnection {
public:
    HttplibWsConnection(std::uint64_t id, std::string remote, std::uint64_t session,
                        const WsOutbox::Limits& limits)
        : id_(id), remote_(std::move(remote)), session_(session), outbox_(limits) {}

    std::uint64_t id() const override { return id_; }
    std::string remote_address() const override { return remote_; }
    std::uint64_t session() const override { return session_; }
    bool open() const override { return !ended_.load() && !close_requested_.load(); }
    WsSend send(std::string_view text) override { return outbox_.push(text); }
    WsSend send_latest(std::string_view text) override { return outbox_.push_latest(text); }
    void close(std::uint16_t code, std::string_view reason) override {
        request_close(code, reason);
    }
    WsConnectionStats stats() const override { return outbox_.stats(); }

    // ---- for the thread that serves the connection
    WsOutbox& outbox() { return outbox_; }
    bool close_requested() const { return close_requested_.load(); }
    void request_close(std::uint16_t code, std::string_view reason) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (close_requested_.load()) {
                return;  // the first counts
            }
            code_   = code;
            reason_ = std::string(reason.substr(0, kMaxCloseReason));
            close_requested_.store(true);
        }
        outbox_.close();  // what is queued is still written, and nothing more is queued
    }
    void requested(std::uint16_t* code, std::string* reason) const {
        const std::lock_guard<std::mutex> lock(mutex_);
        *code   = code_;
        *reason = reason_;
    }
    void end() {
        ended_.store(true);
        outbox_.close();
    }

private:
    static constexpr std::size_t kMaxCloseReason = 123;  // a Close frame holds 125 bytes: 2 of code

    const std::uint64_t id_;
    const std::string remote_;
    const std::uint64_t session_;
    WsOutbox outbox_;
    std::atomic<bool> close_requested_{false};
    std::atomic<bool> ended_{false};
    mutable std::mutex mutex_;
    std::uint16_t code_ = 0;
    std::string reason_;
};

// What the WebSocket endpoint of one running server needs, shared by the threads that serve its
// connections. Owned by the server's Impl, which is not gone until they have all been joined.
struct WsRuntime {
    WsRuntime(std::string endpoint, std::shared_ptr<IWsHandler> h, const ServerConfig& config)
        : path(std::move(endpoint)), handler(std::move(h)), gate(config.max_websockets),
          drain(
              std::chrono::milliseconds(std::max<std::uint32_t>(config.ws_drain_interval_ms, 1U))) {
        limits.max_message_bytes = config.ws_max_send_bytes;
        limits.max_queue_bytes   = config.ws_max_queue_bytes;
    }

    const std::string path;
    const std::shared_ptr<IWsHandler> handler;
    WsGate gate;
    WsOutbox::Limits limits;
    const std::chrono::milliseconds drain;
    std::atomic<bool> stopping{false};
};

httplib::ws::CloseStatus as_status(std::uint16_t code) {
    // An enum with a fixed underlying type holds any value of it, 1013 included, which the
    // library's list of names does not have.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    return static_cast<httplib::ws::CloseStatus>(code);
}

// What admit_upgrade() decided, for serve_websocket(): the library calls the one and then the other
// for an upgrade, on the same thread and with nothing to carry a value from the first to the
// second. Taking it empties it, so that nothing stale is ever found; one that is not there closes
// the connection.
struct AdmittedUpgrade {
    bool valid            = false;
    std::uint64_t session = 0;
};
thread_local AdmittedUpgrade t_admitted;

AdmittedUpgrade take_admitted_upgrade() {
    const AdmittedUpgrade taken = t_admitted;
    t_admitted                  = AdmittedUpgrade();
    return taken;
}

// Serves one connection on the thread that took its upgrade, until it ends, and returns. The thread
// reads with a short timeout and, each time round, writes what the others have queued: nobody else
// touches the socket, so one that does not read can only hold up this thread.
void serve_websocket(WsRuntime& rt, const httplib::Request& request, httplib::ws::WebSocket& ws) {
    const AdmittedUpgrade admitted = take_admitted_upgrade();
    if (!admitted.valid) {
        // Not through the admission of this server: the library did something this code does not
        // know of, and a connection is never served without knowing whose it is.
        ws.close(as_status(ws_close::kInternalError), "not admitted");
        return;
    }
    if (!rt.gate.enter()) {
        // The upgrade was let through because there was room, and another took it meanwhile.
        rt.gate.note_refused_by_cap();
        ws.close(as_status(ws_close::kTryAgainLater), "too many connections");
        return;
    }
    const auto connection = std::make_shared<HttplibWsConnection>(
        rt.gate.next_id(), request.remote_addr, admitted.session, rt.limits);
    ws.set_read_timeout(rt.drain);

    // A handler that throws ends its connection and nothing else.
    const auto guarded = [&](const std::function<void()>& call) {
        try {
            call();
        } catch (...) {
            connection->request_close(ws_close::kInternalError, "internal error");
        }
    };
    guarded([&] { rt.handler->on_open(connection); });

    std::uint16_t code = kCodeAbnormal;
    std::string reason;
    std::string message;
    std::string outgoing;
    for (;;) {
        bool lost = false;
        while (connection->outbox().pop(&outgoing)) {
            if (!ws.send(outgoing)) {
                lost = true;  // the peer is gone, or stopped reading until the write timeout
                break;
            }
            connection->outbox().note_sent(outgoing.size());
        }
        if (lost) {
            break;
        }
        if (connection->close_requested()) {
            connection->requested(&code, &reason);
            ws.close(as_status(code), reason);
            break;
        }
        const httplib::ws::ReadResult read = ws.read(message);
        if (read == httplib::ws::Text) {
            connection->outbox().note_received();
            guarded([&] { rt.handler->on_text(*connection, message); });
        } else if (read == httplib::ws::Binary) {
            connection->request_close(ws_close::kUnsupportedData, "only text is spoken");
        } else if (read == httplib::ws::Fail) {
            if (ws.close_status() != httplib::ws::CloseStatus::Abnormal) {
                code   = static_cast<std::uint16_t>(ws.close_status());
                reason = ws.close_reason();
            }
            break;
        }  // else a Timeout: round again, to write what has been queued meanwhile
    }
    if (rt.stopping.load() && !connection->close_requested()) {
        code   = ws_close::kGoingAway;
        reason = "server stopping";
    }
    connection->end();
    try {
        rt.handler->on_close(*connection, code, reason);
    } catch (...) {  // NOLINT(bugprone-empty-catch): the connection is over whatever it thinks
    }
    rt.gate.leave();
}

// Decides on an upgrade request before the protocol is switched, as for any request: the handler
// may refuse it (with the chain of middleware of the application, which authenticates), and so
// does the cap of connections. A refusal is an ordinary response and the upgrade does not happen.
httplib::Server::HandlerResponse admit_upgrade(WsRuntime& rt, const httplib::Request& req,
                                               httplib::Response& res) {
    if (req.matched_route != rt.path) {
        return httplib::Server::HandlerResponse::Unhandled;
    }
    Request request;
    Response answer;
    if (!translate(req, &request, &answer)) {
        fill(answer, &res);
        return httplib::Server::HandlerResponse::Handled;
    }
    t_admitted                  = AdmittedUpgrade();
    const WsAdmission admission = rt.handler->admit(request);
    if (!admission.accept) {
        rt.gate.note_refused_by_app();
        fill(admission.refusal, &res);
        return httplib::Server::HandlerResponse::Handled;
    }
    if (rt.gate.full()) {
        rt.gate.note_refused_by_cap();
        Response full = Response::error(503, "unavailable", "too many WebSocket connections");
        full.set_header("Retry-After", "1");
        fill(full, &res);
        return httplib::Server::HandlerResponse::Handled;
    }
    t_admitted.valid   = true;
    t_admitted.session = admission.session;
    return httplib::Server::HandlerResponse::Unhandled;
}

// Sets the WebSocket endpoint of `rt` up on the library's server.
void install_websocket(httplib::Server* server, WsRuntime* rt, const ServerConfig& config) {
    // The heartbeat of the library is a thread per connection: off, and the limit of what a
    // client may send is ours.
    server->set_websocket_ping_interval(0);
    server->set_websocket_max_message_length(config.ws_max_message_bytes);
    server->set_pre_request_handler([rt](const httplib::Request& req, httplib::Response& res) {
        return admit_upgrade(*rt, req, res);
    });
    server->WebSocket(
        rt->path,
        [rt](const httplib::Request& req, httplib::ws::WebSocket& ws) {
            serve_websocket(*rt, req, ws);
        },
        nullptr);
}

// What is wrong with a configuration for this server, or "" if nothing is.
std::string why_unfit(const ServerConfig& config, bool has_websocket) {
    if (config.threads == 0) {
        return "at least one thread is needed";
    }
    if (config.max_connections < config.threads) {
        return "max_connections (" + std::to_string(config.max_connections) +
               ") is less than the threads (" + std::to_string(config.threads) +
               "): not every thread could have a connection";
    }
    if (has_websocket && config.max_websockets == 0) {
        return "a WebSocket endpoint needs max_websockets above 0";
    }
    if (config.max_websockets > config.max_connections) {
        return "max_websockets (" + std::to_string(config.max_websockets) +
               ") is more than max_connections (" + std::to_string(config.max_connections) +
               "): a WebSocket is a connection";
    }
    return "";
}

// The limits of the configuration, and what the sockets are told, on the library's server.
void apply_limits(httplib::Server& server, const ServerConfig& config) {
    server.set_read_timeout(std::chrono::milliseconds(config.read_timeout_ms));
    server.set_write_timeout(std::chrono::milliseconds(config.write_timeout_ms));
    // The library counts the keep-alive timeout in whole seconds, and its
    // millisecond overload truncates: 400 ms would become 0, which switches
    // keep-alive off without a word. Round up, so that any non-zero setting keeps
    // connections for at least that long; zero keeps none.
    server.set_keep_alive_timeout(static_cast<time_t>((config.idle_timeout_ms + 999U) / 1000U));
    server.set_payload_max_length(static_cast<std::size_t>(config.max_body_bytes));
    server.set_tcp_nodelay(true);

    // Not SO_REUSEPORT, which the library sets by default on Linux: with it a
    // second server (a second instance of the daemon, say) could listen on the
    // same port without error and be handed half the connections. Only
    // SO_REUSEADDR, which lets a restart reuse a port still in TIME_WAIT.
    //
    // And keepalive, which the connections accepted inherit: a peer that vanished without a FIN
    // (a cable pulled, a phone out of range) is found by the kernel and the connection ends,
    // without a thread of ours to ping it (docs/adr/0007). Idle 15 s, then 3 probes 5 s apart.
    server.set_socket_options([](socket_t sock) {
        // NOLINTBEGIN(misc-include-cleaner): the macros are <sys/socket.h>'s and <netinet/tcp.h>'s
        httplib::set_socket_opt(sock, SOL_SOCKET, SO_REUSEADDR, 1);
        httplib::set_socket_opt(sock, SOL_SOCKET, SO_KEEPALIVE, 1);
        httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPIDLE, kKeepAliveIdleSeconds);
        httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPINTVL, kKeepAliveProbeSeconds);
        httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPCNT, kKeepAliveProbes);
        // NOLINTEND(misc-include-cleaner)
    });
}

// Routes every request to the dispatcher, and every error the library raises itself to this
// project's error body.
void install_dispatcher(httplib::Server& server, Dispatcher dispatcher) {
    // Every request goes to the dispatcher, whatever its method and path.
    //
    // This is registered as a handler for each method, with a pattern that
    // matches any path, rather than done in the library's pre-routing hook: the
    // body of a request is only read, and the size limit applied to it, for a
    // handler that has been routed to. The library's own routing is not
    // otherwise used.
    // One dispatcher, shared by the six handlers, instead of six copies of it.
    const auto shared = std::make_shared<const Dispatcher>(std::move(dispatcher));
    const auto serve  = [shared](const httplib::Request& req, httplib::Response& res) {
        Request request;
        Response answer;
        if (!translate(req, &request, &answer)) {
            fill(answer, &res);
            return;
        }
        try {
            answer = (*shared)(request);
        } catch (...) {
            answer = Response::error(500, "internal_error", "the request could not be processed");
        }
        fill(answer, &res);
    };
    server.set_pre_routing_handler([](const httplib::Request& req, httplib::Response& res) {
        // The library matches its routes with std::regex, which uses stack in
        // proportion to the length of what it matches (about 250 bytes a
        // character with libstdc++, measured). On a thread with a small stack,
        // musl's 128 KB for one, a long enough URL would crash the whole
        // process, before any of our code ran. So a long path is refused here.
        if (req.path.size() > kMaxPathChars) {
            fill(Response::error(414, "uri_too_long", "the path is too long"), &res);
            return httplib::Server::HandlerResponse::Handled;
        }
        return httplib::Server::HandlerResponse::Unhandled;
    });
    const std::string any_path = R"([\s\S]*)";
    server.Get(any_path, serve);
    server.Post(any_path, serve);
    server.Put(any_path, serve);
    server.Patch(any_path, serve);
    server.Delete(any_path, serve);
    server.Options(any_path, serve);

    // An error the library raised itself, before or instead of the dispatcher,
    // leaves an empty body: give it the one error shape of this API. A response
    // that already says what it is (it has a content type) is left alone, which
    // includes the answer to a HEAD request, whose body was dropped on purpose.
    server.set_error_handler([](const httplib::Request&, httplib::Response& res) {
        if (res.body.empty() && !res.has_header("Content-Type")) {
            const Response e = Response::error(res.status, "error", reason_phrase(res.status));
            fill(e, &res);
        }
    });
    server.set_exception_handler(
        [](const httplib::Request&, httplib::Response& res, const std::exception_ptr&) {
            const Response e =
                Response::error(500, "internal_error", "the request could not be processed");
            fill(e, &res);
        });
}

}  // namespace

struct HttplibServer::Impl {
    // Before the server, so that the threads it runs are joined (by stop()) before it is gone.
    std::shared_ptr<WsRuntime> ws;
    std::unique_ptr<CappedPool> pool;
    httplib::Server server;
    std::thread listener;
    std::atomic<bool> listener_returned{false};
    std::uint16_t port = 0;
};

HttplibServer::HttplibServer() = default;

HttplibServer::~HttplibServer() {
    stop();
}

bool HttplibServer::start(const ServerConfig& config, Dispatcher dispatcher, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    if (impl_ != nullptr) {
        return fail("already running");
    }
    if (!dispatcher) {
        return fail("no dispatcher");
    }
    const std::string unfit = why_unfit(config, ws_handler_ != nullptr);
    if (!unfit.empty()) {
        return fail(unfit);
    }

    auto impl                         = std::make_unique<Impl>();
    httplib::Server& server           = impl->server;
    const std::size_t threads         = config.threads;
    const std::size_t max_connections = config.max_connections;
    // The threads that serve requests, and, while there is a WebSocket endpoint, as many more as
    // connections of it are admitted: they hold a thread each for as long as they last.
    const std::size_t max_threads = threads + (ws_handler_ ? config.max_websockets : 0U);

    // The pool is made here, in the thread that called start(), and kept by the server; the library
    // is given a queue that passes on to it when it asks for one. The library asks from the thread
    // it listens in, and the pool makes its threads when it is made: if the system will not give
    // them (a limit on the memory or on the tasks of the process, which is what a configuration
    // can set), the exception would be thrown in a thread nobody catches in and end the process,
    // with no word of why. Made here, it is an error that start() reports.
    try {
        impl->pool = std::make_unique<CappedPool>(threads, max_threads, max_connections);
    } catch (const std::exception& e) {
        return fail(std::string("cannot create the ") + std::to_string(threads) +
                    " serving threads: " + e.what() +
                    " (the process may be limited in memory or in tasks)");
    }
    CappedPool* const pool = impl->pool.get();
    server.new_task_queue  = [pool] { return new BorrowedQueue(pool); };
    apply_limits(server, config);

    install_dispatcher(server, std::move(dispatcher));

    if (ws_handler_) {
        impl->ws = std::make_shared<WsRuntime>(ws_path_, ws_handler_, config);
        install_websocket(&server, impl->ws.get(), config);
    }

    int bound = -1;
    if (config.port == 0) {
        bound = server.bind_to_any_port(config.host);
    } else if (server.bind_to_port(config.host, config.port)) {
        bound = config.port;
    }
    if (bound < 0) {
        return fail("cannot listen on " + config.host + ":" + std::to_string(config.port) +
                    " (the address is invalid, or the port is taken or not permitted)");
    }
    impl->port = static_cast<std::uint16_t>(bound);

    Impl* raw = impl.get();
    try {
        impl->listener = std::thread([raw] {
            raw->server.listen_after_bind();
            raw->listener_returned.store(true);
        });
    } catch (const std::exception& e) {
        return fail(std::string("cannot create the listening thread: ") + e.what() +
                    " (the process may be limited in memory or in tasks)");
    }

    // Return once it is listening. wait_until_ready() would hang if listen
    // failed at once, so look for both outcomes.
    const auto deadline = std::chrono::steady_clock::now() + kStartTimeout;
    while (!server.is_running() && !impl->listener_returned.load()) {
        if (std::chrono::steady_clock::now() > deadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!server.is_running()) {
        server.stop();
        impl->listener.join();
        return fail("the server did not start listening");
    }
    impl_ = std::move(impl);
    return true;
}

void HttplibServer::stop() {
    if (impl_ == nullptr) {
        return;
    }
    // stop() makes listen return; the pool then finishes the requests in
    // progress and joins its threads before the listener thread ends.
    if (impl_->ws != nullptr) {
        impl_->ws->stopping.store(true);  // so that the connections say 1001 when they end
    }
    impl_->server.stop();
    if (impl_->listener.joinable()) {
        impl_->listener.join();
    }
    impl_.reset();
}

bool HttplibServer::running() const {
    return impl_ != nullptr && impl_->server.is_running();
}

std::uint16_t HttplibServer::port() const {
    return impl_ != nullptr ? impl_->port : 0;
}

bool HttplibServer::set_websocket(const std::string& path,
                                  const std::shared_ptr<IWsHandler>& handler, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    if (impl_ != nullptr) {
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
    if (path.size() > kMaxPathChars) {
        return fail("the WebSocket path is too long");
    }
    ws_path_    = path;
    ws_handler_ = handler;
    return true;
}

WsServerStats HttplibServer::ws_stats() const {
    return impl_ != nullptr && impl_->ws != nullptr ? impl_->ws->gate.stats() : WsServerStats();
}

}  // namespace http
}  // namespace webhmi
