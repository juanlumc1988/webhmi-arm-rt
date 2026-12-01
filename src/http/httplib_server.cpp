// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/httplib_server.h"

#include <httplib.h>
#include <sys/socket.h>  // IWYU pragma: keep

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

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
    CappedPool(std::size_t threads, std::size_t max_connections)
        : pool_(threads), max_connections_(max_connections) {}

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
    httplib::ThreadPool pool_;  // unbounded queue: the cap above bounds it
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

}  // namespace

struct HttplibServer::Impl {
    // Before the server, so that the threads it runs are joined (by stop()) before it is gone.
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
    if (config.threads == 0) {
        return fail("at least one thread is needed");
    }
    if (config.max_connections < config.threads) {
        return fail("max_connections (" + std::to_string(config.max_connections) +
                    ") is less than the threads (" + std::to_string(config.threads) +
                    "): not every thread could have a connection");
    }

    auto impl                         = std::make_unique<Impl>();
    httplib::Server& server           = impl->server;
    const std::size_t threads         = config.threads;
    const std::size_t max_connections = config.max_connections;

    // The pool is made here, in the thread that called start(), and kept by the server; the library
    // is given a queue that passes on to it when it asks for one. The library asks from the thread
    // it listens in, and the pool makes its threads when it is made: if the system will not give
    // them (a limit on the memory or on the tasks of the process, which is what a configuration
    // can set), the exception would be thrown in a thread nobody catches in and end the process,
    // with no word of why. Made here, it is an error that start() reports.
    try {
        impl->pool = std::make_unique<CappedPool>(threads, max_connections);
    } catch (const std::exception& e) {
        return fail(std::string("cannot create the ") + std::to_string(threads) +
                    " serving threads: " + e.what() +
                    " (the process may be limited in memory or in tasks)");
    }
    CappedPool* const pool = impl->pool.get();
    server.new_task_queue  = [pool] { return new BorrowedQueue(pool); };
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
    server.set_socket_options([](socket_t sock) {
        // NOLINTNEXTLINE(misc-include-cleaner): the macros are <sys/socket.h>'s
        httplib::set_socket_opt(sock, SOL_SOCKET, SO_REUSEADDR, 1);
    });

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

}  // namespace http
}  // namespace webhmi
