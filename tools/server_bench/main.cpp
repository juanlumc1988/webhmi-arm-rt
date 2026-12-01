// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The program of the server spike: the minimal application (bench_app.h) behind the adapter this
// executable was built with. One executable per adapter, made from this one source, so that the
// size of each is the size of that library and the application, and nothing else; the one built
// with no adapter is the baseline that the others are measured against.
//
//   webhmi-bench-<adapter> [--port N] [--threads N] [--max-connections N] [--idle-ms N]
//
// It prints "webhmi-bench <adapter>: listening on 127.0.0.1:<port>" once it is listening, and
// stops on SIGINT or SIGTERM. scripts/bench-server.sh drives it.

#include <signal.h>  // NOLINT(modernize-deprecated-headers): sigset_t and sigwait are POSIX

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "bench_app.h"
#include "webhmi/http/server.h"

#if defined(WEBHMI_BENCH_HTTPLIB)
#include "webhmi/http/httplib_server.h"
#elif defined(WEBHMI_BENCH_MONGOOSE)
#include "webhmi/http/mongoose_server.h"
#endif

namespace {

#if defined(WEBHMI_BENCH_HTTPLIB)
constexpr const char* kAdapter = "httplib";
std::unique_ptr<webhmi::http::IHttpServer> make_server() {
    return std::make_unique<webhmi::http::HttplibServer>();
}
#elif defined(WEBHMI_BENCH_MONGOOSE)
constexpr const char* kAdapter = "mongoose";
std::unique_ptr<webhmi::http::IHttpServer> make_server() {
    return std::make_unique<webhmi::http::MongooseServer>();
}
#else
constexpr const char* kAdapter = "baseline";
std::unique_ptr<webhmi::http::IHttpServer> make_server() {
    return nullptr;  // no server: the process and the application, to be subtracted
}
#endif

bool number(const char* text, std::uint32_t* out) {
    char* end                 = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || value > 65535UL) {
        return false;
    }
    *out = static_cast<std::uint32_t>(value);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    webhmi::http::ServerConfig config;
    config.port            = 0;
    config.threads         = 2;
    config.max_connections = 64;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string option = argv[i];
        std::uint32_t value      = 0;
        if (!number(argv[i + 1], &value)) {
            std::fprintf(stderr, "webhmi-bench: bad value '%s' for %s\n", argv[i + 1], argv[i]);
            return 2;
        }
        if (option == "--port") {
            config.port = static_cast<std::uint16_t>(value);
        } else if (option == "--threads") {
            config.threads = value;
        } else if (option == "--max-connections") {
            config.max_connections = value;
        } else if (option == "--idle-ms") {
            config.idle_timeout_ms = value;
        } else {
            std::fprintf(stderr, "webhmi-bench: unknown option '%s'\n", argv[i]);
            return 2;
        }
    }

    sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &stop_signals, nullptr);

    const webhmi::http::Dispatcher dispatcher         = webhmi::server_bench::make_dispatcher();
    std::unique_ptr<webhmi::http::IHttpServer> server = make_server();
    std::uint16_t port                                = 0;
    if (server) {
        std::string error;
        if (!server->start(config, dispatcher, &error)) {
            std::fprintf(stderr, "webhmi-bench %s: cannot start: %s\n", kAdapter, error.c_str());
            return 1;
        }
        port = server->port();
    }
    std::printf("webhmi-bench %s: listening on 127.0.0.1:%u\n", kAdapter,
                static_cast<unsigned>(port));
    std::fflush(stdout);

    int received = 0;
    sigwait(&stop_signals, &received);
    if (server) {
        server->stop();
    }
    return 0;
}
