// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The WebSocket load generator of the RT validation (E7.2): opens N clients on one URL, keeps them
// reading for some seconds, and says what came in. wrk and hey do HTTP and no WebSocket, and the
// telemetry of E4 is WebSocket, so this is what puts the connections on the web side while the
// latency of the real-time side is measured.
//
//   webhmi-ws-load --url ws://127.0.0.1:8080/ws [--clients N] [--seconds S]
//                  [--send-bytes N --send-interval-ms N] [--ramp-ms N]
//
// Prints one JSON object. Exit 0 if every client connected and none was closed by the server before
// the end, 1 if not, 2 if the command line is wrong. Each client answers pings (it reads), and
// asks for none itself.

#include <httplib.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Options {
    std::string url;
    std::uint32_t clients          = 8;
    std::uint32_t seconds          = 10;
    std::uint32_t send_bytes       = 0;  // 0: the clients only listen
    std::uint32_t send_interval_ms = 1000;
    std::uint32_t ramp_ms          = 0;  // spread the connections over this long
};

struct Totals {
    std::atomic<std::uint64_t> connected{0};
    std::atomic<std::uint64_t> failed{0};
    std::atomic<std::uint64_t> closed_early{0};
    std::atomic<std::uint64_t> messages{0};
    std::atomic<std::uint64_t> bytes{0};
    std::atomic<std::uint64_t> sent{0};
};

bool number(const char* text, std::uint32_t* out) {
    char* end                      = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (text[0] == '\0' || text[0] == '-' || end == text || *end != '\0' || value > 4000000000ULL) {
        return false;
    }
    *out = static_cast<std::uint32_t>(value);
    return true;
}

const char* kUsage = "usage: webhmi-ws-load --url ws://HOST:PORT/PATH [--clients N] [--seconds S]\n"
                     "                      [--send-bytes N --send-interval-ms N] [--ramp-ms N]\n";

void client_main(const Options& options, std::uint32_t index,
                 std::chrono::steady_clock::time_point end, Totals* totals) {
    if (options.ramp_ms > 0 && options.clients > 1) {
        std::this_thread::sleep_for(std::chrono::milliseconds(
            static_cast<std::uint64_t>(options.ramp_ms) * index / options.clients));
    }
    httplib::ws::WebSocketClient client(options.url);
    client.set_websocket_ping_interval(0);
    if (!client.is_valid() || !client.connect()) {
        ++totals->failed;
        return;
    }
    ++totals->connected;
    client.set_read_timeout(0, 100000);  // wakes up ten times a second to look at the time

    const std::string payload(options.send_bytes, 'x');
    auto next_send = std::chrono::steady_clock::now();
    std::string message;
    while (std::chrono::steady_clock::now() < end) {
        if (options.send_bytes > 0 && std::chrono::steady_clock::now() >= next_send) {
            if (client.send(payload)) {
                ++totals->sent;
            }
            next_send += std::chrono::milliseconds(options.send_interval_ms);
        }
        const httplib::ws::ReadResult result = client.read(message);
        if (result == httplib::ws::Text || result == httplib::ws::Binary) {
            ++totals->messages;
            totals->bytes += message.size();
        } else if (result == httplib::ws::Fail) {
            if (std::chrono::steady_clock::now() < end) {
                ++totals->closed_early;  // the server ended it, or the connection broke
            }
            return;
        }
    }
    client.close();
}

enum class Parsed { kRun, kHelp, kBad };

// The number an option takes, in the field it sets. False if `option` is not one that takes one.
bool set_number(const std::string& option, std::uint32_t n, Options* options) {
    if (option == "--clients") {
        options->clients = n;
    } else if (option == "--seconds") {
        options->seconds = n;
    } else if (option == "--send-bytes") {
        options->send_bytes = n;
    } else if (option == "--send-interval-ms") {
        options->send_interval_ms = n;
    } else if (option == "--ramp-ms") {
        options->ramp_ms = n;
    } else {
        return false;
    }
    return true;
}

bool takes_a_number(const std::string& option) {
    return option == "--clients" || option == "--seconds" || option == "--send-bytes" ||
           option == "--send-interval-ms" || option == "--ramp-ms";
}

Parsed parse_arguments(int argc, char** argv, Options* options) {
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--help" || option == "-h") {
            return Parsed::kHelp;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "webhmi-ws-load: option '%s' needs a value\n%s", option.c_str(),
                         kUsage);
            return Parsed::kBad;
        }
        const char* value = argv[++i];
        std::uint32_t n   = 0;
        if (option == "--url") {
            options->url = value;
        } else if (takes_a_number(option)) {
            if (!number(value, &n)) {
                std::fprintf(stderr, "webhmi-ws-load: bad value '%s' for %s\n", value,
                             option.c_str());
                return Parsed::kBad;
            }
            set_number(option, n, options);
        } else {
            std::fprintf(stderr, "webhmi-ws-load: unknown option '%s'\n%s", option.c_str(), kUsage);
            return Parsed::kBad;
        }
    }
    if (options->url.rfind("ws://", 0) != 0 || options->clients == 0 || options->clients > 1024 ||
        options->seconds == 0 || options->send_interval_ms == 0) {
        std::fprintf(
            stderr,
            "webhmi-ws-load: a ws:// URL, 1 to 1024 clients, and at least a second are needed\n%s",
            kUsage);
        return Parsed::kBad;
    }
    return Parsed::kRun;
}

void print_summary(const Options& options, const Totals& totals, double elapsed) {
    std::printf("{\"clients\":%u,\"connected\":%llu,\"failed\":%llu,\"closed_early\":%llu,"
                "\"messages\":%llu,"
                "\"bytes\":%llu,\"sent\":%llu,\"seconds\":%.2f,\"messages_per_s\":%.1f}\n",
                options.clients, static_cast<unsigned long long>(totals.connected.load()),
                static_cast<unsigned long long>(totals.failed.load()),
                static_cast<unsigned long long>(totals.closed_early.load()),
                static_cast<unsigned long long>(totals.messages.load()),
                static_cast<unsigned long long>(totals.bytes.load()),
                static_cast<unsigned long long>(totals.sent.load()), elapsed,
                elapsed > 0 ? static_cast<double>(totals.messages.load()) / elapsed : 0.0);
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    switch (parse_arguments(argc, argv, &options)) {
    case Parsed::kHelp:
        std::fputs(kUsage, stdout);
        return 0;
    case Parsed::kBad:
        return 2;
    case Parsed::kRun:
        break;
    }

    Totals totals;
    const auto started = std::chrono::steady_clock::now();
    const auto end     = started + std::chrono::seconds(options.seconds);
    std::vector<std::thread> clients;
    clients.reserve(options.clients);
    for (std::uint32_t i = 0; i < options.clients; ++i) {
        clients.emplace_back(client_main, std::cref(options), i, end, &totals);
    }
    for (std::thread& t : clients) {
        t.join();
    }
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    print_summary(options, totals, elapsed);
    return totals.failed.load() == 0 && totals.closed_early.load() == 0 ? 0 : 1;
}
