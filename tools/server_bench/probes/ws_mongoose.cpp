// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What a WebSocket connection costs on Mongoose (E5, docs/adr/0005): the same as ws_httplib.cpp, on
// the library's own API, since the IHttpServer interface has no WebSocket until E4. A WebSocket at
// /ws that pushes 64 bytes ten times a second to each connection, and GET /ping. One thread, one
// event loop: a connection costs its buffers and no thread.
//
//   webhmi-bench-ws-mongoose [--port N]
//
// Prints "webhmi-bench ws-mongoose: listening on 127.0.0.1:<port>"; stops on SIGINT and SIGTERM.

#include <mongoose.h>
#include <signal.h>  // NOLINT(modernize-deprecated-headers): sigset_t and sigwait are POSIX

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace {

void on_event(mg_connection* c, int ev, void* ev_data) {
    if (ev != MG_EV_HTTP_MSG) {
        return;
    }
    auto* message = static_cast<mg_http_message*>(ev_data);
    if (mg_match(message->uri, mg_str("/ws"), nullptr)) {
        mg_ws_upgrade(c, message, nullptr);
    } else if (mg_match(message->uri, mg_str("/ping"), nullptr)) {
        mg_http_reply(c, 200, "Content-Type: text/plain\r\n", "pong");
    } else {
        mg_http_reply(c, 404, "", "");
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::uint32_t port = 0;
    for (int i = 1; i < argc; ++i) {
        char* end = nullptr;
        if (std::string(argv[i]) != "--port" || i + 1 >= argc) {
            std::fprintf(stderr, "webhmi-bench ws-mongoose: bad or incomplete option '%s'\n",
                         argv[i]);
            return 2;
        }
        const unsigned long value = std::strtoul(argv[++i], &end, 10);
        if (end == argv[i] || *end != '\0' || value > 65535UL) {
            std::fprintf(stderr, "webhmi-bench ws-mongoose: bad value '%s' for --port\n", argv[i]);
            return 2;
        }
        port = static_cast<std::uint32_t>(value);
    }

    mg_mgr manager;
    mg_mgr_init(&manager);
    const std::string url   = "http://127.0.0.1:" + std::to_string(port);
    mg_connection* listener = mg_http_listen(&manager, url.c_str(), on_event, nullptr);
    if (listener == nullptr) {
        std::fprintf(stderr, "webhmi-bench ws-mongoose: cannot listen\n");
        return 1;
    }
    std::printf("webhmi-bench ws-mongoose: listening on 127.0.0.1:%u\n",
                static_cast<unsigned>(mg_ntohs(listener->loc.port)));
    std::fflush(stdout);

    // The signal is waited for by a thread of its own: the loop is the one thread that serves.
    sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &stop_signals, nullptr);
    std::atomic<bool> stop{false};
    std::thread waiter([&stop_signals, &stop] {
        int received = 0;
        sigwait(&stop_signals, &received);
        stop = true;
    });

    const std::string tick(64, 't');
    std::uint64_t next_push = mg_millis() + 100;
    while (!stop.load()) {
        mg_mgr_poll(&manager, 20);
        if (mg_millis() >= next_push) {
            next_push += 100;
            for (mg_connection* c = manager.conns; c != nullptr; c = c->next) {
                if (c->is_websocket) {
                    mg_ws_send(c, tick.data(), tick.size(), WEBSOCKET_OP_TEXT);
                }
            }
        }
    }
    waiter.join();
    mg_mgr_free(&manager);
    return 0;
}
