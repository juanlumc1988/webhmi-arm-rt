// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// E5.1, the early check before E4: what the HTTP library chosen for the first adapter does
// about WebSocket, in the version this project pins, and what it costs. These are tests and not
// notes so that the claims of ADR-0005 stay true: a new version of the library that changes one
// of them fails here, before the telemetry (E4) is built on it.
//
// They use the library's server and its own client directly, with the pool of threads the
// adapter uses, because the adapter does not expose WebSocket yet (that is E4.1, after the
// decision of M4).

#include <httplib.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "child_process.h"
#include "tcp_client.h"
#include "thread_ids.h"

using namespace std::chrono_literals;
using webhmi::testing_support::ChildProcess;
using webhmi::testing_support::command_for;
using webhmi::testing_support::TcpClient;
using webhmi::testing_support::ThreadIds;
using webhmi::testing_support::threads_now;
using webhmi::testing_support::threads_since;

namespace {

template <typename Condition> bool wait_for(Condition condition, std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

// A server of the library with a pool of `threads` (and up to `max_threads` when it is asked
// for more than that, if not 0), as the adapter sets one up, and a WebSocket at /ws.
class WsServer {
public:
    explicit WsServer(std::size_t threads, std::size_t max_threads = 0) {
        server.new_task_queue = [threads, max_threads] {
            return new httplib::ThreadPool(threads, max_threads);
        };
        server.Get("/ping", [](const httplib::Request&, httplib::Response& res) {
            res.set_content("pong", "text/plain");
        });
    }
    ~WsServer() { stop(); }
    WsServer(const WsServer&)            = delete;
    WsServer& operator=(const WsServer&) = delete;

    // The WebSocket at /ws. Through the overload that takes a selector of sub-protocols (none is
    // selected): the one without it makes the static analyser report a leak inside the library's
    // own push_back of a unique_ptr, which is not one, and this one does not.
    void websocket(httplib::Server::WebSocketHandler handler) {
        server.WebSocket("/ws", std::move(handler), nullptr);
    }

    void start() {
        port     = server.bind_to_any_port("127.0.0.1");
        listener = std::thread([this] { server.listen_after_bind(); });
        server.wait_until_ready();
    }
    void stop() {
        server.stop();
        if (listener.joinable()) {
            listener.join();
        }
    }
    std::string url() const { return "ws://127.0.0.1:" + std::to_string(port) + "/ws"; }

    httplib::Server server;
    int port = 0;
    std::thread listener;
};

// Echoes what it reads, keeping the kind of the message, until the connection ends.
void echo(const httplib::Request& /*request*/, httplib::ws::WebSocket& ws) {
    std::string message;
    for (;;) {
        const httplib::ws::ReadResult kind = ws.read(message);
        if (kind == httplib::ws::Text) {
            ws.send(message);
        } else if (kind == httplib::ws::Binary) {
            ws.send(message.data(), message.size());
        } else {
            return;
        }
    }
}

// ---- a WebSocket client at the level of the bytes, for what the library's client does not do:
// it never sends a message in pieces and it always answers a ping.

// One frame as a client must send it: masked.
std::string client_frame(std::uint8_t opcode, bool fin, const std::string& payload) {
    std::string frame;
    frame.push_back(static_cast<char>((fin ? 0x80 : 0x00) | opcode));
    frame.push_back(static_cast<char>(0x80 | payload.size()));  // under 126 bytes
    const char mask[4] = {0x11, 0x22, 0x33, 0x44};
    frame.append(mask, 4);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        frame.push_back(static_cast<char>(payload[i] ^ mask[i % 4]));
    }
    return frame;
}

// The handshake of RFC 6455 section 1.3, whose key and answer are the RFC's own.
bool handshake(TcpClient* client, std::uint16_t port, std::string* answer,
               int receive_buffer_bytes = 0) {
    const std::string request =
        "GET /ws HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
        "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
    if (!client->connect_to(port, receive_buffer_bytes) || !client->send_all(request)) {
        return false;
    }
    // The answer ends at the blank line; nothing follows until a frame is sent.
    *answer = client->read_until_close(300);
    return answer->find("101") != std::string::npos;
}

}  // namespace

// ---- what the library does ----------------------------------------------------------------

TEST(HttplibWebSocket, TheHandshakeIsTheOneOfRfc6455) {
    WsServer s(2);
    s.websocket(echo);
    s.start();
    TcpClient client;
    std::string answer;
    ASSERT_TRUE(handshake(&client, static_cast<std::uint16_t>(s.port), &answer)) << answer;
    EXPECT_NE(answer.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo="), std::string::npos)
        << "the accept value the RFC gives for its sample key: " << answer;
}

TEST(HttplibWebSocket, TextAndBinaryMessagesComeBackAsWhatTheyWere) {
    WsServer s(2);
    s.websocket(echo);
    s.start();
    httplib::ws::WebSocketClient client(s.url());
    client.set_websocket_ping_interval(0);
    ASSERT_TRUE(client.connect());

    ASSERT_TRUE(client.send(std::string("hello, \xC3\xA9")));  // text, with a character of UTF-8
    std::string text;
    ASSERT_EQ(client.read(text), httplib::ws::Text);
    EXPECT_EQ(text, "hello, \xC3\xA9");

    const std::string bytes("\x00\x01\xFF\x00z", 5);  // binary, with NULs
    ASSERT_TRUE(client.send(bytes.data(), bytes.size()));
    std::string binary;
    ASSERT_EQ(client.read(binary), httplib::ws::Binary);
    EXPECT_EQ(binary, bytes);
}

TEST(HttplibWebSocket, AMessageSentInPiecesIsOneMessageToTheHandler) {
    WsServer s(2);
    std::atomic<int> messages{0};
    std::string seen;
    std::atomic<bool> done{false};
    s.websocket([&](const httplib::Request&, httplib::ws::WebSocket& ws) {
        std::string message;
        while (ws.read(message) != httplib::ws::Fail) {
            seen = message;
            ++messages;
            ws.send(message);
        }
        done = true;
    });
    s.start();

    TcpClient client;
    std::string answer;
    ASSERT_TRUE(handshake(&client, static_cast<std::uint16_t>(s.port), &answer)) << answer;
    // A text frame that is not the last, a ping in the middle (which a message may be
    // interrupted by), and the continuation.
    ASSERT_TRUE(client.send_all(client_frame(0x1, false, "hello ")));
    ASSERT_TRUE(client.send_all(client_frame(0x9, true, "mid")));
    ASSERT_TRUE(client.send_all(client_frame(0x0, true, "world")));
    const std::string back = client.read_until_close(500);

    ASSERT_TRUE(wait_for([&] { return messages.load() >= 1; }, 2000ms));
    EXPECT_EQ(messages.load(), 1) << "three frames, one message";
    EXPECT_EQ(seen, "hello world");
    // The answer: a pong with the ping's payload, and the echo of the whole message.
    EXPECT_NE(back.find(std::string("\x8A\x03mid", 5)), std::string::npos) << "the pong";
    EXPECT_NE(back.find(std::string("\x81\x0Bhello world", 13)), std::string::npos)
        << "the echo of the message made whole";
}

TEST(HttplibWebSocket, ClosingEndsTheHandlerWithTheStatusAndTheReasonOfTheOtherSide) {
    WsServer s(2);
    std::atomic<int> status{0};
    std::string reason;
    std::atomic<bool> done{false};
    s.websocket([&](const httplib::Request&, httplib::ws::WebSocket& ws) {
        std::string message;
        while (ws.read(message) != httplib::ws::Fail) {
        }
        status = static_cast<int>(ws.close_status());
        reason = ws.close_reason();
        done   = true;
    });
    s.start();
    httplib::ws::WebSocketClient client(s.url());
    client.set_websocket_ping_interval(0);
    ASSERT_TRUE(client.connect());
    client.close(httplib::ws::CloseStatus::GoingAway, "bye");
    ASSERT_TRUE(wait_for([&] { return done.load(); }, 2000ms));
    EXPECT_EQ(status.load(), 1001);
    EXPECT_EQ(reason, "bye");
}

TEST(HttplibWebSocket, TheServerCanCloseAndSaysWhy) {
    WsServer s(2);
    s.websocket([](const httplib::Request&, httplib::ws::WebSocket& ws) {
        ws.close(httplib::ws::CloseStatus::PolicyViolation, "too many clients");
    });
    s.start();
    httplib::ws::WebSocketClient client(s.url());
    client.set_websocket_ping_interval(0);
    ASSERT_TRUE(client.connect());
    std::string message;
    EXPECT_EQ(client.read(message), httplib::ws::Fail);
    EXPECT_EQ(static_cast<int>(client.close_status()), 1008);
    EXPECT_EQ(client.close_reason(), "too many clients");
}

TEST(HttplibWebSocket, AMessageLargerThanTheLimitClosesTheConnectionWithMessageTooBig) {
    WsServer s(2);
    s.server.set_websocket_max_message_length(1000);
    std::atomic<int> received{0};
    std::atomic<bool> done{false};
    s.websocket([&](const httplib::Request&, httplib::ws::WebSocket& ws) {
        std::string message;
        while (ws.read(message) != httplib::ws::Fail) {
            ++received;
        }
        done = true;
    });
    s.start();
    httplib::ws::WebSocketClient client(s.url());
    client.set_websocket_ping_interval(0);
    ASSERT_TRUE(client.connect());
    ASSERT_TRUE(client.send(std::string(900, 'a')));
    ASSERT_TRUE(wait_for([&] { return received.load() == 1; }, 2000ms)) << "within the limit";
    client.send(std::string(2000, 'b'));
    ASSERT_TRUE(wait_for([&] { return done.load(); }, 2000ms));
    EXPECT_EQ(received.load(), 1) << "the large one never reached the handler";
    std::string message;
    EXPECT_EQ(client.read(message), httplib::ws::Fail);
    EXPECT_EQ(static_cast<int>(client.close_status()), 1009);
}

TEST(HttplibWebSocket, ADeadClientIsFoundByThePingsAndTheConnectionEnds) {
    WsServer s(2);
    s.server.set_websocket_ping_interval(1);
    s.server.set_websocket_max_missed_pongs(1);
    std::atomic<bool> done{false};
    s.websocket([&](const httplib::Request&, httplib::ws::WebSocket& ws) {
        std::string message;
        while (ws.read(message) != httplib::ws::Fail) {
        }
        done = true;
    });
    s.start();
    // The library's client answers a ping when it reads, and this one never reads: to the server
    // it is a peer that has stopped answering.
    httplib::ws::WebSocketClient client(s.url());
    client.set_websocket_ping_interval(0);
    ASSERT_TRUE(client.connect());
    EXPECT_TRUE(wait_for([&] { return done.load(); }, 6000ms))
        << "a ping every second and one unanswered is enough";
}

TEST(HttplibWebSocket, AnAnsweringClientIsKeptWhileItIsThere) {
    WsServer s(2);
    s.server.set_websocket_ping_interval(1);
    // Three unanswered, and not one: a client that answers a ping within 200 ms is not ended, and a
    // machine that is busy (a CI runner, with something else on both CPUs) may not run it for a
    // second.
    s.server.set_websocket_max_missed_pongs(3);
    std::atomic<bool> done{false};
    s.websocket([&](const httplib::Request&, httplib::ws::WebSocket& ws) {
        std::string message;
        while (ws.read(message) != httplib::ws::Fail) {
        }
        done = true;
    });
    s.start();
    httplib::ws::WebSocketClient client(s.url());
    client.set_websocket_ping_interval(0);
    ASSERT_TRUE(client.connect());
    client.set_read_timeout(0, 200000);
    const auto until = std::chrono::steady_clock::now() + 2500ms;
    while (std::chrono::steady_clock::now() < until) {
        std::string message;
        client.read(message);  // answers the pings; nothing else comes
    }
    EXPECT_FALSE(done.load()) << "two pings, each one answered";
    EXPECT_TRUE(client.is_open());
}

// ---- what it costs, which is what decides how E4 is built ---------------------------------

// A connection is served by one thread of the pool for as long as it lasts: the handler is the
// loop that reads. With the pool of the adapter, as many WebSocket connections as it has threads
// leave nothing for anyone else.
TEST(HttplibWebSocket, EachConnectionHoldsAThreadOfThePoolForAsLongAsItLasts) {
    WsServer s(2);
    std::atomic<int> inside{0};
    s.websocket([&](const httplib::Request& r, httplib::ws::WebSocket& ws) {
        ++inside;
        echo(r, ws);
        --inside;
    });
    s.start();
    std::vector<std::unique_ptr<httplib::ws::WebSocketClient>> clients;
    for (int i = 0; i < 2; ++i) {
        clients.push_back(std::make_unique<httplib::ws::WebSocketClient>(s.url()));
        clients.back()->set_websocket_ping_interval(0);
        ASSERT_TRUE(clients.back()->connect());
    }
    ASSERT_TRUE(wait_for([&] { return inside.load() == 2; }, 2000ms));

    httplib::Client rest("127.0.0.1", s.port);
    rest.set_read_timeout(0, 400000);
    rest.set_connection_timeout(0, 400000);
    EXPECT_FALSE(rest.Get("/ping")) << "both threads are in a WebSocket: a plain request waits";

    clients[0]->close();
    ASSERT_TRUE(wait_for([&] { return inside.load() == 1; }, 2000ms));
    httplib::Client again("127.0.0.1", s.port);
    again.set_read_timeout(2, 0);
    const httplib::Result answer = again.Get("/ping");
    ASSERT_TRUE(answer) << "a thread is free again";
    EXPECT_EQ(answer->body, "pong");
}

// And a thread more for the heartbeat of each, unless it is turned off.
TEST(HttplibWebSocket, TheHeartbeatCostsAThreadPerConnectionUnlessItIsTurnedOff) {
    for (const time_t ping_interval : {time_t{30}, time_t{0}}) {
        const ThreadIds outside = threads_now();
        WsServer s(2);
        s.server.set_websocket_ping_interval(ping_interval);
        std::atomic<int> inside{0};
        s.websocket([&](const httplib::Request& r, httplib::ws::WebSocket& ws) {
            ++inside;
            echo(r, ws);
            --inside;
        });
        s.start();
        // The server's own threads are the listener and the two of the pool, and the pool is made
        // by the listener after the server says it is ready: wait for them, or the ones that
        // follow would be counted as the cost of the connections (as they were under TSan).
        ASSERT_TRUE(wait_for([&] { return threads_since(outside) >= 3; }, 2000ms))
            << "the listener and the two threads of the pool";
        const ThreadIds before = threads_now();
        std::vector<std::unique_ptr<httplib::ws::WebSocketClient>> clients;
        for (int i = 0; i < 2; ++i) {
            clients.push_back(std::make_unique<httplib::ws::WebSocketClient>(s.url()));
            clients.back()->set_websocket_ping_interval(0);  // the client's own is not the point
            ASSERT_TRUE(clients.back()->connect());
        }
        ASSERT_TRUE(wait_for([&] { return inside.load() == 2; }, 2000ms));
        if (ping_interval > 0) {
            ASSERT_TRUE(wait_for([&] { return threads_since(before) >= 2; }, 2000ms))
                << "a heartbeat thread for each of the two connections";
            EXPECT_EQ(threads_since(before), 2U)
                << "interval " << ping_interval
                << " s: the pool's threads already existed, the heartbeats are new";
        } else {
            EXPECT_EQ(threads_since(before), 0U) << "no heartbeat: no thread beyond the pool's";
        }
    }
}

// A pool that may grow, which the library has, is the way to keep the plain requests served
// while WebSocket connections last: the base threads are for the requests, and the connections
// take threads beyond them, up to the maximum. The application caps the connections.
TEST(HttplibWebSocket, APoolThatMayGrowKeepsServingRequestsWhileConnectionsLast) {
    WsServer s(2, 6);  // two threads, up to six
    std::atomic<int> inside{0};
    s.websocket([&](const httplib::Request& r, httplib::ws::WebSocket& ws) {
        ++inside;
        echo(r, ws);
        --inside;
    });
    s.start();
    std::vector<std::unique_ptr<httplib::ws::WebSocketClient>> clients;
    for (int i = 0; i < 4; ++i) {
        clients.push_back(std::make_unique<httplib::ws::WebSocketClient>(s.url()));
        clients.back()->set_websocket_ping_interval(0);
        ASSERT_TRUE(clients.back()->connect()) << i;
    }
    ASSERT_TRUE(wait_for([&] { return inside.load() == 4; }, 3000ms))
        << "four at once, on a base of 2";

    httplib::Client rest("127.0.0.1", s.port);
    rest.set_read_timeout(2, 0);
    const httplib::Result answer = rest.Get("/ping");
    ASSERT_TRUE(answer) << "and a plain request is still served";
    EXPECT_EQ(answer->body, "pong");
}

// Stopping the server does not wait for the connections to end: it ends them.
TEST(HttplibWebSocket, StoppingTheServerEndsTheOpenConnections) {
    WsServer s(2);
    std::atomic<bool> done{false};
    s.websocket([&](const httplib::Request& r, httplib::ws::WebSocket& ws) {
        echo(r, ws);
        done = true;
    });
    s.start();
    httplib::ws::WebSocketClient client(s.url());
    client.set_websocket_ping_interval(0);
    ASSERT_TRUE(client.connect());
    const auto started = std::chrono::steady_clock::now();
    s.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - started, 3s)
        << "it did not hang on the connection";
    EXPECT_TRUE(done.load()) << "the handler was ended, not left reading";
}

// ---- the generator of load of E7.2, against a server that pushes -------------------------------

namespace {

// Pushes a small message every 20 ms to each connection, until it ends.
void push_forever(const httplib::Request& /*request*/, httplib::ws::WebSocket& ws) {
    ws.set_read_timeout(0, 20000);
    std::string message;
    while (ws.is_open()) {
        const httplib::ws::ReadResult kind = ws.read(message);
        if (kind == httplib::ws::Fail) {
            return;
        }
        if (!ws.send("tick")) {
            return;
        }
    }
}

std::string last_number_after(const std::string& text, const std::string& key) {
    const std::size_t at = text.find("\"" + key + "\":");
    if (at == std::string::npos) {
        return "";
    }
    const std::size_t from = at + key.size() + 3;
    return text.substr(from, text.find_first_of(",}", from) - from);
}

}  // namespace

// ---- what the adapter of E4.1 relies on (docs/adr/0007)
// ------------------------------------------
//
// The thread of a connection reads and writes in turns, so a read has to be able to give up and be
// resumed, a write from another thread has to be safe, and a write to a peer that does not read has
// to be bounded by the write timeout and not hang.

TEST(HttplibWebSocket, AReadWithATimeoutGivesUpAndGoesOnWhereItWas) {
    WsServer s(2);
    std::atomic<int> timeouts{0};
    std::atomic<int> messages{0};
    s.websocket([&](const httplib::Request&, httplib::ws::WebSocket& ws) {
        ws.set_read_timeout(30ms);
        std::string message;
        for (;;) {
            const httplib::ws::ReadResult r = ws.read(message);
            if (r == httplib::ws::Timeout) {
                ++timeouts;
            } else if (r == httplib::ws::Text) {
                ++messages;
                ws.send(message);
            } else {
                return;
            }
        }
    });
    s.start();
    httplib::ws::WebSocketClient client(s.url());
    client.set_websocket_ping_interval(0);
    ASSERT_TRUE(client.connect());
    ASSERT_TRUE(wait_for([&] { return timeouts.load() >= 3; }, 3000ms))
        << "it comes back while nothing is sent";
    ASSERT_TRUE(client.send(std::string("after the waiting")));
    std::string back;
    ASSERT_EQ(client.read(back), httplib::ws::Text);
    EXPECT_EQ(back, "after the waiting") << "and the connection was never harmed by it";
    EXPECT_EQ(messages.load(), 1);
}

TEST(HttplibWebSocket, ASendFromAnotherThreadWhileTheHandlerReadsIsSafeAndArrives) {
    WsServer s(2);
    std::mutex mutex;
    httplib::ws::WebSocket* connection = nullptr;
    std::atomic<bool> in_handler{false};
    s.websocket([&](const httplib::Request&, httplib::ws::WebSocket& ws) {
        ws.set_read_timeout(20ms);
        {
            const std::lock_guard<std::mutex> lock(mutex);
            connection = &ws;
        }
        in_handler = true;
        std::string message;
        while (true) {
            const httplib::ws::ReadResult r = ws.read(message);
            if (r == httplib::ws::Fail) {
                break;
            }
            if (r == httplib::ws::Text) {
                ws.send("echo " + message);
            }
        }
        {
            const std::lock_guard<std::mutex> lock(mutex);
            connection = nullptr;
        }
        in_handler = false;
    });
    s.start();
    httplib::ws::WebSocketClient client(s.url());
    client.set_websocket_ping_interval(0);
    ASSERT_TRUE(client.connect());
    ASSERT_TRUE(wait_for([&] { return in_handler.load(); }, 2000ms));
    // Another thread writes while the handler's thread is reading and answering.
    std::thread writer([&] {
        for (int i = 0; i < 50; ++i) {
            const std::lock_guard<std::mutex> lock(mutex);
            if (connection != nullptr) {
                connection->send("pushed " + std::to_string(i));
            }
        }
    });
    for (int i = 0; i < 20; ++i) {
        ASSERT_TRUE(client.send("m" + std::to_string(i)));
    }
    writer.join();
    int pushed = 0;
    int echoed = 0;
    std::string got;
    while (pushed < 50 || echoed < 20) {
        ASSERT_EQ(client.read(got), httplib::ws::Text)
            << pushed << " pushed, " << echoed << " echoed";
        (got.compare(0, 6, "pushed") == 0 ? pushed : echoed)++;
    }
    EXPECT_EQ(pushed, 50);
    EXPECT_EQ(echoed, 20);
}

TEST(HttplibWebSocket, ASendToAPeerThatDoesNotReadBlocksForTheWriteTimeoutAndThenFails) {
    WsServer s(2);
    s.server.set_write_timeout(std::chrono::milliseconds(300));
    std::atomic<bool> failed{false};
    std::atomic<bool> go{false};
    std::atomic<long long> failing_send_ms{0};
    std::atomic<long long> bytes{0};
    s.websocket([&](const httplib::Request&, httplib::ws::WebSocket& ws) {
        // The client's handshake reads until the server falls silent: send nothing until it is
        // done.
        while (!go.load()) {
            std::this_thread::sleep_for(1ms);
        }
        const std::string chunk(std::size_t{64} * 1024, 'x');
        // The kernel takes a few megabytes before a send blocks: more than that is sent, and the
        // time of the one that fails is the one that counts.
        for (int i = 0; i < 2048 && !failed.load(); ++i) {
            const auto before = std::chrono::steady_clock::now();
            if (!ws.send(chunk)) {
                failing_send_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - before)
                                      .count();
                failed = true;
            } else {
                bytes += static_cast<long long>(chunk.size());
            }
        }
    });
    s.start();
    TcpClient client;
    std::string answer;
    ASSERT_TRUE(handshake(&client, static_cast<std::uint16_t>(s.port), &answer, 4096)) << answer;
    go = true;  // and from here the client never reads
    ASSERT_TRUE(wait_for([&] { return failed.load(); }, 20000ms))
        << bytes.load() << " bytes sent and no failure";
    EXPECT_GE(failing_send_ms.load(), 250) << "it waited for the write timeout";
    EXPECT_LE(failing_send_ms.load(), 3000) << "and no longer than that, however slow the machine";
}

TEST(WsLoad, OpensTheClientsReadsWhatIsPushedAndSaysSo) {
    WsServer s(8);
    s.server.set_websocket_ping_interval(0);
    s.websocket(push_forever);
    s.start();

    ChildProcess load;
    ASSERT_TRUE(load.start(command_for(WEBHMI_EMULATOR, WEBHMI_WS_LOAD_PATH,
                                       {"--url", s.url(), "--clients", "4", "--seconds", "2"})));
    int code = -99;
    ASSERT_TRUE(load.wait_exit(30000, &code)) << load.stderr_text();
    const std::string out = load.stdout_text();
    EXPECT_EQ(code, 0) << out << load.stderr_text();
    EXPECT_EQ(last_number_after(out, "connected"), "4") << out;
    EXPECT_EQ(last_number_after(out, "failed"), "0") << out;
    EXPECT_EQ(last_number_after(out, "closed_early"), "0") << out;
    EXPECT_GT(std::stoull(last_number_after(out, "messages")), 40U)
        << "four clients, each pushed to every 20 ms for two seconds: " << out;
}

TEST(WsLoad, FailsAndSaysWhichClientsCouldNotConnectWhenNothingListens) {
    ChildProcess load;
    ASSERT_TRUE(load.start(
        command_for(WEBHMI_EMULATOR, WEBHMI_WS_LOAD_PATH,
                    {"--url", "ws://127.0.0.1:1/ws", "--clients", "3", "--seconds", "1"})));
    int code = -99;
    ASSERT_TRUE(load.wait_exit(30000, &code));
    EXPECT_EQ(code, 1);
    EXPECT_EQ(last_number_after(load.stdout_text(), "failed"), "3") << load.stdout_text();
}

TEST(WsLoad, FailsWhenTheServerEndsTheConnectionsBeforeTheEnd) {
    WsServer s(4);
    s.server.set_websocket_ping_interval(0);
    s.websocket([](const httplib::Request&, httplib::ws::WebSocket& ws) {
        std::this_thread::sleep_for(300ms);
        ws.close(httplib::ws::CloseStatus::GoingAway, "bye");
    });
    s.start();
    ChildProcess load;
    ASSERT_TRUE(load.start(command_for(WEBHMI_EMULATOR, WEBHMI_WS_LOAD_PATH,
                                       {"--url", s.url(), "--clients", "2", "--seconds", "2"})));
    int code = -99;
    ASSERT_TRUE(load.wait_exit(30000, &code));
    EXPECT_EQ(code, 1) << load.stdout_text();
    EXPECT_EQ(last_number_after(load.stdout_text(), "closed_early"), "2") << load.stdout_text();
}

TEST(WsLoad, RefusesAWrongCommandLine) {
    for (const std::vector<std::string>& args : {std::vector<std::string>{},
                                                 {"--url", "http://x/"},
                                                 {"--url", "ws://x/", "--clients", "0"},
                                                 {"--url", "ws://x/", "--seconds", "soon"},
                                                 {"--bogus", "1"}}) {
        ChildProcess load;
        ASSERT_TRUE(load.start(command_for(WEBHMI_EMULATOR, WEBHMI_WS_LOAD_PATH, args)));
        int code = -99;
        ASSERT_TRUE(load.wait_exit(10000, &code));
        EXPECT_EQ(code, 2);
    }
}
