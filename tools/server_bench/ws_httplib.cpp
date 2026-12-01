// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What a WebSocket connection costs on cpp-httplib (E5, docs/adr/0005): a server of the library's
// own with a WebSocket at /ws that pushes 64 bytes ten times a second to each connection, as a
// telemetry stream at 10 Hz would, and a plain GET /ping beside it. The pool is the one that E4
// would use: a base of `--threads` for requests, growing up to `--threads` plus `--max-websockets`
// for the connections, because a connection holds the thread that serves it.
//
//   webhmi-bench-ws-httplib [--port N] [--threads N] [--max-websockets N] [--heartbeat]
//
// --heartbeat leaves the library's own ping of each connection on (a thread each); the default
// turns it off, which is how a server that pings from the thread that pushes would run.
// Prints "webhmi-bench ws-httplib: listening on 127.0.0.1:<port>"; stops on SIGINT and SIGTERM.

#include <httplib.h>
#include <signal.h>  // NOLINT(modernize-deprecated-headers): sigset_t and sigwait are POSIX

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace {

bool number(const char* text, std::uint32_t* out) {
    char* end                 = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (text[0] == '\0' || end == text || *end != '\0' || value > 65535UL) {
        return false;
    }
    *out = static_cast<std::uint32_t>(value);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint32_t port           = 0;
    std::uint32_t threads        = 2;
    std::uint32_t max_websockets = 16;
    bool heartbeat               = false;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--heartbeat") {
            heartbeat = true;
        } else if (i + 1 < argc &&
                   (option == "--port" || option == "--threads" || option == "--max-websockets")) {
            std::uint32_t value = 0;
            if (!number(argv[++i], &value)) {
                std::fprintf(stderr, "webhmi-bench ws-httplib: bad value '%s' for %s\n", argv[i],
                             option.c_str());
                return 2;
            }
            (option == "--port" ? port : option == "--threads" ? threads : max_websockets) = value;
        } else {
            std::fprintf(stderr, "webhmi-bench ws-httplib: bad or incomplete option '%s'\n",
                         option.c_str());
            return 2;
        }
    }

    sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &stop_signals, nullptr);

    httplib::Server server;
    server.new_task_queue = [threads, max_websockets] {
        return new httplib::ThreadPool(threads, static_cast<std::size_t>(threads) + max_websockets);
    };
    if (!heartbeat) {
        server.set_websocket_ping_interval(0);
    }
    server.Get("/ping", [](const httplib::Request&, httplib::Response& response) {
        response.set_content("pong", "text/plain");
    });
    server.WebSocket("/ws", [](const httplib::Request&, httplib::ws::WebSocket& ws) {
        const std::string tick(64, 't');
        std::string message;
        ws.set_read_timeout(0, 100000);  // wakes ten times a second, which is the pace of the push
        while (ws.is_open()) {
            if (ws.read(message) == httplib::ws::Fail || !ws.send(tick)) {
                return;
            }
        }
    });

    int bound = -1;
    if (port == 0) {
        bound = server.bind_to_any_port("127.0.0.1");
    } else if (server.bind_to_port("127.0.0.1", static_cast<int>(port))) {
        bound = static_cast<int>(port);
    }
    if (bound < 0) {
        std::fprintf(stderr, "webhmi-bench ws-httplib: cannot listen\n");
        return 1;
    }
    std::thread listener([&server] { server.listen_after_bind(); });
    server.wait_until_ready();
    std::printf("webhmi-bench ws-httplib: listening on 127.0.0.1:%d\n", bound);
    std::fflush(stdout);

    int received = 0;
    sigwait(&stop_signals, &received);
    server.stop();
    listener.join();
    return 0;
}
