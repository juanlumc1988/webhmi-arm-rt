// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// E4.1 and E4.3: what is particular to the adapter of cpp-httplib behind the WebSocket layer
// (docs/adr/0007), beyond the contract that it shares with the fake: what its connections cost in
// threads, what the kernel is told about idle peers, that plain requests are still served while the
// connections last, and, the point of the design, that a client that does not read costs one
// message of memory and nobody else's time.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "tcp_client.h"
#include "thread_ids.h"
#include "webhmi/http/httplib_server.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"
#include "ws_client.h"

namespace {

using namespace std::chrono_literals;

using webhmi::http::HttplibServer;
using webhmi::http::IWsConnection;
using webhmi::http::IWsHandler;
using webhmi::http::Request;
using webhmi::http::Response;
using webhmi::http::ServerConfig;
using webhmi::http::WsAdmission;
using webhmi::http::WsSend;
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::ThreadIds;
using webhmi::testing_support::threads_now;
using webhmi::testing_support::threads_since;
using webhmi::testing_support::WsRawClient;

template <typename Condition> bool wait_for(Condition condition, std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

// Keeps the connections it is given, and says nothing.
class Keeper final : public IWsHandler {
public:
    WsAdmission admit(const Request& /*request*/) override { return WsAdmission::accepted(); }
    void on_open(const std::shared_ptr<IWsConnection>& connection) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        connections_.push_back(connection);
    }
    void on_text(IWsConnection& /*connection*/, std::string_view /*text*/) override {}
    void on_close(IWsConnection& connection, std::uint16_t code,
                  std::string_view /*reason*/) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        closed_.emplace_back(connection.id(), code);
    }
    std::size_t opened() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return connections_.size();
    }
    std::shared_ptr<IWsConnection> connection(std::size_t i) const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return i < connections_.size() ? connections_[i] : nullptr;
    }
    bool closed(std::uint64_t id, std::uint16_t* code) const {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto found = std::find_if(closed_.begin(), closed_.end(),
                                        [id](const auto& c) { return c.first == id; });
        if (found == closed_.end()) {
            return false;
        }
        *code = found->second;
        return true;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<IWsConnection>> connections_;
    std::vector<std::pair<std::uint64_t, std::uint16_t>> closed_;
};

ServerConfig config(std::uint32_t threads, std::uint32_t websockets) {
    ServerConfig c;
    c.port                 = 0;
    c.threads              = threads;
    c.max_connections      = 32;
    c.max_websockets       = websockets;
    c.ws_drain_interval_ms = 5;
    c.read_timeout_ms      = 2000;
    c.write_timeout_ms     = 2000;
    return c;
}

webhmi::http::Dispatcher pong() {
    return [](const Request& r) {
        if (r.path == "/ping") {
            Response ok;
            ok.body = "pong";
            return ok;
        }
        return Response::error(404, "not_found", "nothing here");
    };
}

// Whether the kernel keeps its keepalive timer on the established connection(s) of this process
// that are to `port` (the server's side: its local port). The timer, "2" in the `tr` column of
// /proc/net/tcp, runs only for a socket with SO_KEEPALIVE set, and only while it is idle.
struct TcpState {
    int established    = 0;
    int with_keepalive = 0;
};
TcpState server_side_sockets(std::uint16_t port) {
    TcpState state;
    std::ifstream table("/proc/net/tcp");
    std::string line;
    std::getline(table, line);  // the header
    while (std::getline(table, line)) {
        std::istringstream in(line);
        std::string slot;
        std::string local;
        std::string remote;
        std::string st;
        std::string queues;
        std::string timer;
        in >> slot >> local >> remote >> st >> queues >> timer;
        const std::size_t colon = local.find(':');
        if (colon == std::string::npos || st != "01") {
            continue;
        }
        const unsigned long local_port = std::stoul(local.substr(colon + 1), nullptr, 16);
        if (local_port != port) {
            continue;
        }
        ++state.established;
        // "tr:tm->when": 02 is the keepalive timer.
        if (timer.compare(0, 2, "02") == 0) {
            ++state.with_keepalive;
        }
    }
    return state;
}

}  // namespace

TEST(HttplibWs, TheKernelIsToldToProbeAnIdlePeerOnEveryConnectionItAccepts) {
    HttplibServer server;
    const auto keeper = std::make_shared<Keeper>();
    std::string error;
    ASSERT_TRUE(server.set_websocket("/ws", keeper, &error)) << error;
    ASSERT_TRUE(server.start(config(2, 2), pong(), &error)) << error;

    WsRawClient a;
    WsRawClient b;
    ASSERT_TRUE(a.open(server.port(), "/ws"));
    ASSERT_TRUE(b.open(server.port(), "/ws"));
    ASSERT_TRUE(wait_for([&] { return keeper->opened() == 2; }, 3000ms));
    ASSERT_TRUE(
        wait_for([&] { return server_side_sockets(server.port()).established == 2; }, 3000ms));
    // The timer is armed once the connection has been quiet for a moment.
    EXPECT_TRUE(
        wait_for([&] { return server_side_sockets(server.port()).with_keepalive == 2; }, 3000ms))
        << "established: " << server_side_sockets(server.port()).established
        << ", with the keepalive timer: " << server_side_sockets(server.port()).with_keepalive;
}

TEST(HttplibWs, ConnectionsCostNoThreadBeyondThePoolsAndTheHeartbeatOfTheLibraryIsOff) {
    HttplibServer server;
    const auto keeper = std::make_shared<Keeper>();
    std::string error;
    ASSERT_TRUE(server.set_websocket("/ws", keeper, &error)) << error;
    const ThreadIds before_start = threads_now();
    ASSERT_TRUE(server.start(config(2, 4), pong(), &error)) << error;
    // The listener and the two threads of the pool: made by the listener, so wait for them.
    ASSERT_TRUE(wait_for([&] { return threads_since(before_start) >= 3; }, 3000ms));
    const ThreadIds before_connections = threads_now();

    std::vector<std::unique_ptr<WsRawClient>> clients;
    for (int i = 0; i < 4; ++i) {
        clients.push_back(std::make_unique<WsRawClient>());
        ASSERT_TRUE(clients.back()->open(server.port(), "/ws")) << i;
    }
    ASSERT_TRUE(wait_for([&] { return keeper->opened() == 4; }, 3000ms));
    // Four connections hold four threads: the two of the pool, and two that the pool made for them
    // (it grows to threads + max_websockets). None for a heartbeat, none for a writer.
    EXPECT_TRUE(wait_for([&] { return threads_since(before_connections) == 2; }, 3000ms))
        << threads_since(before_connections) << " new threads for 4 connections on a pool of 2";
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(threads_since(before_connections), 2U) << "and it stays at that";
}

TEST(HttplibWs, PlainRequestsAreStillServedWhileEveryWebSocketIsOpen) {
    HttplibServer server;
    const auto keeper = std::make_shared<Keeper>();
    std::string error;
    ASSERT_TRUE(server.set_websocket("/ws", keeper, &error)) << error;
    ASSERT_TRUE(server.start(config(2, 3), pong(), &error)) << error;
    std::vector<std::unique_ptr<WsRawClient>> clients;
    for (int i = 0; i < 3; ++i) {
        clients.push_back(std::make_unique<WsRawClient>());
        ASSERT_TRUE(clients.back()->open(server.port(), "/ws")) << i;
    }
    ASSERT_TRUE(wait_for([&] { return keeper->opened() == 3; }, 3000ms));
    // Two threads are for requests whatever the WebSockets do: two requests at once are served.
    std::atomic<int> served{0};
    std::vector<std::thread> requests;
    requests.reserve(2);
    for (int i = 0; i < 2; ++i) {
        requests.emplace_back([&] {
            const auto answer = http_exchange(server.port(), "GET", "/ping");
            if (answer.status == 200 && answer.body == "pong") {
                ++served;
            }
        });
    }
    for (std::thread& t : requests) {
        t.join();
    }
    EXPECT_EQ(served.load(), 2);
}

// The point of the design. A client that stopped reading, and one that reads: the application sends
// to both as the pump will, with send_latest, and for as long as the first one holds its own thread
// (until the write timeout ends it), the second goes on receiving everything, in time.
TEST(HttplibWs, AClientThatDoesNotReadCostsOneMessageOfMemoryAndNobodyElsesTime) {
    ServerConfig c       = config(2, 4);
    c.write_timeout_ms   = 1500;
    c.ws_max_send_bytes  = 128U * 1024U;
    c.ws_max_queue_bytes = 256U * 1024U;
    HttplibServer server;
    const auto keeper = std::make_shared<Keeper>();
    std::string error;
    ASSERT_TRUE(server.set_websocket("/ws", keeper, &error)) << error;
    ASSERT_TRUE(server.start(c, pong(), &error)) << error;

    WsRawClient slow;   // never reads, with a small buffer, so that the server's fills
    WsRawClient quick;  // reads everything
    ASSERT_TRUE(slow.open(server.port(), "/ws", nullptr, nullptr, "", 4096));
    ASSERT_TRUE(quick.open(server.port(), "/ws"));
    ASSERT_TRUE(wait_for([&] { return keeper->opened() == 2; }, 3000ms));
    const std::shared_ptr<IWsConnection> to_slow  = keeper->connection(0);
    const std::shared_ptr<IWsConnection> to_quick = keeper->connection(1);

    // The "frames" of a telemetry stream, big enough to fill the slow client's path in a second.
    constexpr int kFrames        = 200;
    constexpr std::size_t kBytes = std::size_t{32} * 1024;
    std::atomic<int> received{0};
    std::atomic<long long> worst_gap_ms{0};
    std::atomic<bool> in_order{true};
    std::thread reader([&] {
        auto last  = std::chrono::steady_clock::now();
        int expect = 0;
        while (received.load() < kFrames) {
            std::string text;
            if (!quick.read_text(&text, 5000)) {
                break;
            }
            const auto now = std::chrono::steady_clock::now();
            worst_gap_ms   = std::max<long long>(
                worst_gap_ms.load(),
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count());
            last = now;
            // The number is at the front: "<n>:" and then padding.
            if (std::stoi(text) != expect) {
                in_order = false;
            }
            ++expect;
            ++received;
        }
    });

    long long replaced_slow = 0;
    for (int i = 0; i < kFrames; ++i) {
        const std::string frame = std::to_string(i) + ":" + std::string(kBytes, 'p');
        // To the quick one, in order (plain sends: it keeps up); to the slow one, the latest.
        ASSERT_EQ(to_quick->send(frame), WsSend::kQueued) << i;
        if (to_slow->send_latest(frame) == WsSend::kReplaced) {
            ++replaced_slow;
        }
        std::this_thread::sleep_for(5ms);
    }
    reader.join();

    EXPECT_EQ(received.load(), kFrames) << "the client that reads got every frame";
    EXPECT_TRUE(in_order.load()) << "in order";
    EXPECT_LT(worst_gap_ms.load(), 400) << "and none was held up by the other one's stall";
    EXPECT_GT(replaced_slow, 0) << "the slow client's frames were replaced, not queued";
    EXPECT_LE(to_slow->stats().queued_bytes, kBytes + 16)
        << "what is held for it is one frame at most";
    EXPECT_EQ(to_quick->stats().messages_replaced, 0U)
        << "the one that keeps up is never told it lost one";

    // The write timeout ends the slow client's connection, which the handler is told of. How soon
    // the buffers of the kernel are full depends on how often the connection's thread got to write,
    // which a loaded machine (a sanitizer, an emulator) makes less often: so it goes on being fed,
    // a frame every few milliseconds, until the connection ends or there is no more patience.
    std::uint16_t code           = 0;
    const std::string last_frame = "last:" + std::string(kBytes, 'p');
    const auto patience          = std::chrono::steady_clock::now() + 30s;
    while (!keeper->closed(to_slow->id(), &code) && std::chrono::steady_clock::now() < patience) {
        to_slow->send_latest(last_frame);
        std::this_thread::sleep_for(2ms);
    }
    EXPECT_TRUE(keeper->closed(to_slow->id(), &code))
        << "the connection of a client that never reads ended by itself";
    EXPECT_EQ(code, webhmi::http::ws_close::kAbnormal);
    EXPECT_FALSE(to_slow->open());
}
