// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// E4.3: the clients of the telemetry. The hub is played against the in-memory server, whose clients
// take a frame only when the test says so, which is exactly what a client that does not keep up is:
// no thread, no timing, no socket, and every case exact. What a real slow client does to a real
// server (and that the others are not held up by it) is tested in test_httplib_ws.cpp.

#include "webhmi/telemetry/hub.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "webhmi/http/fake_server.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"

namespace {

using namespace std::chrono_literals;

using webhmi::http::FakeHttpServer;
using webhmi::http::FakeWsClient;
using webhmi::http::Request;
using webhmi::http::Response;
using webhmi::http::ServerConfig;
using webhmi::http::WsAdmission;
using webhmi::telemetry::Hub;
using webhmi::telemetry::HubOptions;
using webhmi::telemetry::SlowClientPolicy;
namespace ws_close = webhmi::http::ws_close;

// A hub on the in-memory server, with a clock that the test moves.
class HubTest : public ::testing::Test {
protected:
    void SetUp() override { make_hub(HubOptions()); }
    void TearDown() override {
        if (server) {
            server->stop();
        }
    }

    void make_hub(const HubOptions& options, Hub::Admit admit = Hub::Admit()) {
        if (server) {
            server->stop();
        }
        hub    = std::make_shared<Hub>(options, std::move(admit), [this] { return now; });
        server = std::make_unique<FakeHttpServer>();
        std::string error;
        ASSERT_TRUE(server->set_websocket("/telemetry", hub, &error)) << error;
        ServerConfig config;
        config.max_websockets    = 8;
        config.ws_max_send_bytes = 200;
        ASSERT_TRUE(server->start(
            config, [](const Request&) { return Response(); }, &error))
            << error;
    }

    std::shared_ptr<FakeWsClient> connect() {
        Request request;
        request.path                      = "/telemetry";
        request.remote_address            = "10.0.0.1";
        const FakeHttpServer::WsConnect c = server->connect_websocket(request);
        EXPECT_TRUE(c.client != nullptr) << c.refusal.status;
        return c.client;
    }

    static std::string frame(int n) { return "{\"frame\":" + std::to_string(n) + "}"; }

    std::unique_ptr<FakeHttpServer> server;
    std::shared_ptr<Hub> hub;
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::time_point{} + 1000s;
};

}  // namespace

TEST_F(HubTest, HasListenersOnlyWhileAConnectionIsOpen) {
    EXPECT_FALSE(hub->has_listeners());
    const auto a = connect();
    EXPECT_TRUE(hub->has_listeners());
    const auto b = connect();
    a->close(ws_close::kNormal, "");
    EXPECT_TRUE(hub->has_listeners()) << "one is left";
    b->close(ws_close::kNormal, "");
    EXPECT_FALSE(hub->has_listeners());
    EXPECT_EQ(hub->counters().opened, 2U);
    EXPECT_EQ(hub->counters().closed, 2U);
    EXPECT_EQ(hub->counters().connections, 0U);
}

TEST_F(HubTest, EveryConnectionGetsTheFrame) {
    const auto a = connect();
    const auto b = connect();
    const auto c = connect();
    hub->publish(frame(1));
    for (const auto& client : {a, b, c}) {
        std::string got;
        ASSERT_TRUE(client->take(&got));
        EXPECT_EQ(got, frame(1));
        EXPECT_FALSE(client->take(&got)) << "once";
    }
    EXPECT_EQ(hub->counters().frames_queued, 3U);
    EXPECT_EQ(hub->counters().frames_replaced, 0U);
}

TEST_F(HubTest, AClientThatKeepsUpIsNeverToldItLostAFrame) {
    const auto a = connect();
    const auto b = connect();
    for (int i = 0; i < 20; ++i) {
        hub->publish(frame(i));
        std::string got;
        ASSERT_TRUE(a->take(&got));
        ASSERT_TRUE(b->take(&got));
        EXPECT_EQ(got, frame(i));
        now += 100ms;
    }
    EXPECT_EQ(hub->counters().frames_queued, 40U);
    EXPECT_EQ(hub->counters().frames_replaced, 0U);
    EXPECT_EQ(hub->counters().slow_episodes, 0U);
}

TEST_F(HubTest, ASlowClientHoldsOneFrameAndTheOthersAreNotAffectedByIt) {
    const auto slow  = connect();
    const auto quick = connect();
    std::string got;
    for (int i = 0; i < 20; ++i) {
        hub->publish(frame(i));
        ASSERT_TRUE(quick->take(&got)) << i;
        EXPECT_EQ(got, frame(i)) << "the one that keeps up gets each, in order";
        now += 100ms;
    }
    // The slow one took nothing: what is held for it is one frame, the latest, and the memory with
    // it.
    const auto info = hub->connections();
    ASSERT_EQ(info.size(), 2U);
    std::size_t held       = 0;
    std::uint64_t replaced = 0;
    for (const auto& c : info) {
        if (c.stats.messages_replaced > 0) {
            held     = c.stats.queued_bytes;
            replaced = c.stats.messages_replaced;
        }
    }
    EXPECT_EQ(held, frame(19).size()) << "one frame, whatever it did not do";
    EXPECT_EQ(replaced, 19U);
    ASSERT_TRUE(slow->take(&got));
    EXPECT_EQ(got, frame(19)) << "and it is the latest when it does take";
    EXPECT_FALSE(slow->take(&got)) << "not the 19 it missed";
    EXPECT_EQ(hub->counters().frames_replaced, 19U);
    EXPECT_EQ(hub->counters().frames_queued, 21U)
        << "20 to the quick one, and the first to the slow";
}

TEST_F(HubTest, ASlowEpisodeIsCountedOnceWhenAClientPassesTheLimitAndEndsWhenItTakesAFrame) {
    HubOptions options;
    options.slow_client_ms = 1000;
    make_hub(options);
    const auto client = connect();
    std::string got;
    hub->publish(frame(0));  // queued
    now += 100ms;
    hub->publish(frame(1));  // replaces: the client is not taking them, from here
    for (int i = 0; i < 8; ++i) {
        now += 100ms;
        hub->publish(frame(2 + i));
    }
    EXPECT_EQ(hub->counters().slow_episodes, 0U) << "800 ms of not taking: not yet";
    now += 100ms;
    hub->publish(frame(10));
    EXPECT_EQ(hub->counters().slow_episodes, 0U) << "900 ms: not yet";
    now += 100ms;
    hub->publish(frame(11));
    EXPECT_EQ(hub->counters().slow_episodes, 1U) << "1000 ms, the limit";
    now += 400ms;
    hub->publish(frame(12));
    EXPECT_EQ(hub->counters().slow_episodes, 1U) << "the same episode, counted once";
    EXPECT_TRUE(hub->connections()[0].slow);
    EXPECT_TRUE(client->open()) << "the default policy keeps it";

    ASSERT_TRUE(client->take(&got));  // it can take frames again
    now += 100ms;
    hub->publish(frame(13));  // queued, not replaced: it is keeping up
    EXPECT_FALSE(hub->connections()[0].slow);
    ASSERT_TRUE(client->take(&got));
    now += 100ms;
    hub->publish(frame(14));
    for (int i = 0; i < 11; ++i) {
        now += 100ms;
        hub->publish(frame(15 + i));
    }
    EXPECT_EQ(hub->counters().slow_episodes, 2U) << "and another, when it stopped again";
}

TEST_F(HubTest, TheDisconnectPolicyClosesASlowClientOnceWithTryAgainLaterAndGivesItNoMore) {
    HubOptions options;
    options.slow_client    = SlowClientPolicy::kDisconnect;
    options.slow_client_ms = 1000;
    make_hub(options);
    const auto slow  = connect();
    const auto quick = connect();
    std::string got;
    for (int i = 0; i < 15; ++i) {
        hub->publish(frame(i));
        ASSERT_TRUE(quick->take(&got));
        now += 100ms;
    }
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(slow->closed_by_server(&code, &reason)) << "it went past a second";
    EXPECT_EQ(code, ws_close::kTryAgainLater);
    EXPECT_EQ(reason, "too slow");
    EXPECT_EQ(hub->counters().slow_disconnects, 1U);
    EXPECT_EQ(hub->counters().slow_episodes, 1U);
    EXPECT_EQ(hub->counters().connections, 1U) << "only the one that keeps up is left";
    EXPECT_TRUE(quick->open());
    // And the one that was closed is not given more, so its counters do not go on.
    const std::uint64_t replaced = hub->counters().frames_replaced;
    hub->publish(frame(99));
    EXPECT_EQ(hub->counters().frames_replaced, replaced);
}

TEST_F(HubTest, TheDropPolicyNeverDisconnectsHoweverLongItLasts) {
    HubOptions options;
    options.slow_client_ms = 200;
    make_hub(options);
    const auto client = connect();
    for (int i = 0; i < 200; ++i) {
        hub->publish(frame(i));
        now += 100ms;
    }
    EXPECT_TRUE(client->open());
    EXPECT_EQ(hub->counters().slow_disconnects, 0U);
    EXPECT_EQ(hub->counters().slow_episodes, 1U);
}

TEST_F(HubTest, AFrameTooLargeForAConnectionIsCountedAndTheClientIsNotCalledSlowForIt) {
    const auto client = connect();
    hub->publish(std::string(300, 'x'));  // the connections here carry 200 bytes at most
    hub->publish(std::string(300, 'x'));
    EXPECT_EQ(hub->counters().frames_refused, 2U);
    EXPECT_EQ(hub->counters().frames_replaced, 0U);
    EXPECT_EQ(hub->counters().slow_episodes, 0U);
    std::string got;
    EXPECT_FALSE(client->take(&got));
    hub->publish(frame(1));
    ASSERT_TRUE(client->take(&got)) << "and the connection is as it was";
}

TEST_F(HubTest, TheApplicationsDecisionOnAnUpgradeIsTheHubs) {
    make_hub(HubOptions(), [](const Request& request) {
        return request.header("Authorization").has_value()
                   ? WsAdmission::accepted()
                   : WsAdmission::refused(Response::error(401, "unauthorized", "who are you"));
    });
    Request anonymous;
    anonymous.path = "/telemetry";
    EXPECT_EQ(server->connect_websocket(anonymous).refusal.status, 401);
    Request known = anonymous;
    known.headers.emplace_back("Authorization", "Bearer x");
    EXPECT_TRUE(server->connect_websocket(known).client != nullptr);
    EXPECT_EQ(hub->counters().opened, 1U);
}

// ---- what a client says

TEST_F(HubTest, APingIsAnsweredWithAPongThatCarriesItsId) {
    const auto client = connect();
    std::string got;
    ASSERT_TRUE(client->send_text(R"({"v":1,"type":"ping"})"));
    ASSERT_TRUE(client->take(&got));
    EXPECT_EQ(got, R"({"v":1,"type":"pong"})");
    ASSERT_TRUE(client->send_text(R"({"v":1,"type":"ping","id":"abc"})"));
    ASSERT_TRUE(client->take(&got));
    EXPECT_EQ(got, R"({"v":1,"type":"pong","id":"abc"})");
    ASSERT_TRUE(client->send_text(R"({"v":1,"type":"ping","id":-7})"));
    ASSERT_TRUE(client->take(&got));
    EXPECT_EQ(got, R"({"v":1,"type":"pong","id":-7})");
    EXPECT_EQ(hub->counters().client_messages, 3U);
    EXPECT_EQ(hub->counters().client_errors, 0U);
}

TEST_F(HubTest, AnUnknownTypeIsAnsweredWithAnErrorAndTheConnectionStays) {
    const auto client = connect();
    ASSERT_TRUE(client->send_text(R"({"v":1,"type":"subscribe","signals":[1]})"));
    std::string got;
    ASSERT_TRUE(client->take(&got));
    EXPECT_NE(got.find(R"("code":"unknown_type")"), std::string::npos) << got;
    EXPECT_TRUE(client->open());
    EXPECT_EQ(hub->counters().client_errors, 1U);
}

TEST_F(HubTest, TextThatIsNotJsonIsAnsweredWithAnErrorAndClosedWith1007) {
    const auto client = connect();
    ASSERT_TRUE(client->send_text("hello"));
    std::string got;
    ASSERT_TRUE(client->take(&got));
    EXPECT_NE(got.find(R"("code":"bad_json")"), std::string::npos) << got;
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->closed_by_server(&code, &reason));
    EXPECT_EQ(code, ws_close::kInvalidPayload);
    EXPECT_EQ(hub->counters().connections, 0U);
}

TEST_F(HubTest, JsonThatIsNotAMessageIsAnsweredWithAnErrorAndClosedWith1008) {
    for (const char* text :
         {R"([1,2])", R"({"type":"ping"})", R"({"v":"1","type":"ping"})", R"({"v":1})",
          R"({"v":1,"type":5})", R"({"v":1,"type":"ping","id":{}})"}) {
        const auto client = connect();
        ASSERT_TRUE(client->send_text(text)) << text;
        std::string got;
        ASSERT_TRUE(client->take(&got)) << text;
        EXPECT_NE(got.find(R"("code":"bad_message")"), std::string::npos) << text << ": " << got;
        std::uint16_t code = 0;
        std::string reason;
        ASSERT_TRUE(client->closed_by_server(&code, &reason)) << text;
        EXPECT_EQ(code, ws_close::kPolicyViolation) << text;
    }
}

TEST_F(HubTest, AVersionThisServerDoesNotSpeakIsAnsweredWithTheOnesItDoesAndClosedWith1008) {
    const auto client = connect();
    ASSERT_TRUE(client->send_text(R"({"v":2,"type":"ping"})"));
    std::string got;
    ASSERT_TRUE(client->take(&got));
    EXPECT_NE(got.find(R"("code":"unsupported_version")"), std::string::npos) << got;
    EXPECT_NE(got.find(R"("supported":[1])"), std::string::npos) << got;
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->closed_by_server(&code, &reason));
    EXPECT_EQ(code, ws_close::kPolicyViolation);
}

// ---- threads

TEST_F(HubTest, ConnectionsComingAndGoingWhileFramesArePublishedIsSafe) {
    std::atomic<bool> stop{false};
    std::thread publisher([&] {
        int n = 0;
        while (!stop.load()) {
            hub->publish(frame(n++));
        }
    });
    std::vector<std::thread> clients;
    clients.reserve(4);
    for (int t = 0; t < 4; ++t) {
        clients.emplace_back([&] {
            for (int i = 0; i < 200; ++i) {
                Request request;
                request.path = "/telemetry";
                auto c       = server->connect_websocket(request);
                if (c.client) {
                    std::string got;
                    c.client->take(&got);
                    c.client->send_text(R"({"v":1,"type":"ping"})");
                    c.client->close(ws_close::kNormal, "");
                }
            }
        });
    }
    for (std::thread& t : clients) {
        t.join();
    }
    stop = true;
    publisher.join();
    EXPECT_EQ(hub->counters().connections, 0U);
    EXPECT_EQ(hub->counters().opened, hub->counters().closed);
    EXPECT_FALSE(hub->has_listeners());
}

// ---- the sessions of the connections (docs/adr/0008)

namespace {

// Sessions that the test ends: what the daemon asks of the session store, without one.
struct FakeSessions {
    std::set<std::uint64_t> alive;
    std::vector<std::uint64_t> touched;
    int asked = 0;

    HubOptions options() {
        HubOptions o;
        o.session_alive = [this](std::uint64_t id) {
            ++asked;
            return alive.count(id) != 0;
        };
        o.session_touch = [this](std::uint64_t id) {
            touched.push_back(id);
            return alive.count(id) != 0;
        };
        return o;
    }
};

}  // namespace

class HubSessions : public HubTest {
protected:
    // Admits as `session`, whatever it asks.
    void make_hub_with(const HubOptions& options) {
        make_hub(options, [this](const Request&) { return WsAdmission::accepted(next_session); });
    }

    FakeSessions sessions;
    std::uint64_t next_session = 7;
};

TEST_F(HubSessions, AConnectionKnowsTheSessionItWasAdmittedUnder) {
    make_hub_with(sessions.options());
    sessions.alive = {7, 8};
    const auto a   = connect();
    next_session   = 8;
    const auto b   = connect();
    ASSERT_EQ(hub->connections().size(), 2U);
    hub->on_tick();
    EXPECT_EQ(sessions.asked, 2) << "each one's own session";
    EXPECT_TRUE(a->open());
    EXPECT_TRUE(b->open());
}

TEST_F(HubSessions, AConnectionWhoseSessionHasEndedIsClosedWith1008OnTheNextLook) {
    make_hub_with(sessions.options());
    sessions.alive  = {7};
    const auto mine = connect();
    next_session    = 8;
    sessions.alive.insert(8);
    const auto other = connect();

    now += 1500ms;
    sessions.alive.erase(7);  // logged out, or idled out
    hub->on_tick();

    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(mine->closed_by_server(&code, &reason));
    EXPECT_EQ(code, ws_close::kPolicyViolation);
    EXPECT_EQ(reason, "session ended");
    EXPECT_FALSE(other->closed_by_server(&code, &reason)) << "the other session lives";
    EXPECT_EQ(hub->counters().session_ended, 1U);
    EXPECT_EQ(hub->counters().connections, 1U);
}

TEST_F(HubSessions, TheSessionsAreLookedAtOncePerIntervalAndNotOnEveryTick) {
    make_hub_with(sessions.options());
    sessions.alive    = {7};
    const auto client = connect();
    hub->on_tick();
    EXPECT_EQ(sessions.asked, 1);
    sessions.alive.clear();
    for (int i = 0; i < 9; ++i) {
        now += 100ms;
        hub->on_tick();
    }
    EXPECT_EQ(sessions.asked, 1) << "900 ms since the last look";
    EXPECT_TRUE(client->open());
    now += 100ms;
    hub->on_tick();
    EXPECT_EQ(sessions.asked, 2);
    EXPECT_FALSE(client->open());
}

TEST_F(HubSessions, AConnectionWithNoSessionIsNotKeptWhenSessionsAreChecked) {
    make_hub_with(sessions.options());
    next_session      = 0;  // admitted by something that did not know of a session
    const auto client = connect();
    hub->on_tick();
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->closed_by_server(&code, &reason));
    EXPECT_EQ(code, ws_close::kPolicyViolation);
    EXPECT_EQ(sessions.asked, 0) << "0 is not asked about: it is no session";
}

TEST_F(HubSessions, WithoutALoginNoConnectionIsEverClosedForItsSession) {
    make_hub(HubOptions());  // no callbacks
    const auto client = connect();
    for (int i = 0; i < 5; ++i) {
        now += 2s;
        hub->on_tick();
    }
    EXPECT_TRUE(client->open());
    EXPECT_EQ(hub->counters().session_ended, 0U);
}

TEST_F(HubSessions, AClosedConnectionIsNotGivenFramesAndIsClosedOnce) {
    make_hub_with(sessions.options());
    sessions.alive    = {7};
    const auto client = connect();
    sessions.alive.clear();
    hub->on_tick();
    now += 1s;
    hub->on_tick();
    hub->on_tick();
    EXPECT_EQ(hub->counters().session_ended, 1U);
    std::string got;
    hub->publish(frame(1));
    EXPECT_FALSE(client->take(&got)) << "nothing is given to a connection that is ending";
}

TEST_F(HubSessions, APingIsUseOfTheSessionAndIsAnsweredAsLongAsItLives) {
    make_hub_with(sessions.options());
    sessions.alive    = {7};
    const auto client = connect();
    ASSERT_TRUE(client->send_text(R"({"v":1,"type":"ping","id":1})"));
    std::string got;
    ASSERT_TRUE(client->take(&got));
    EXPECT_EQ(got, R"({"v":1,"type":"pong","id":1})");
    EXPECT_EQ(sessions.touched, (std::vector<std::uint64_t>{7}));
}

TEST_F(HubSessions, APingOnASessionThatHasEndedEndsTheConnectionWithoutAnAnswer) {
    make_hub_with(sessions.options());
    sessions.alive    = {7};
    const auto client = connect();
    sessions.alive.clear();
    ASSERT_TRUE(client->send_text(R"({"v":1,"type":"ping"})"));
    std::string got;
    EXPECT_FALSE(client->take(&got)) << "no pong for a session that is gone";
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->closed_by_server(&code, &reason));
    EXPECT_EQ(code, ws_close::kPolicyViolation);
    EXPECT_EQ(reason, "session ended");
    EXPECT_EQ(hub->counters().session_ended, 1U);
}

TEST_F(HubSessions, MessagesThatAreNotPingsAreNotUse) {
    make_hub_with(sessions.options());
    sessions.alive    = {7};
    const auto client = connect();
    ASSERT_TRUE(client->send_text(R"({"v":1,"type":"subscribe"})"));
    EXPECT_TRUE(sessions.touched.empty()) << "a client that says nothing the protocol knows would "
                                             "otherwise keep a session alive for ever";
}

namespace {

// A connection that takes its time to end, as a real one does: close() only asks.
class SlowToEnd final : public webhmi::http::IWsConnection {
public:
    explicit SlowToEnd(std::uint64_t session) : session_(session) {}
    std::uint64_t id() const override { return 1; }
    std::string remote_address() const override { return "10.0.0.1"; }
    std::uint64_t session() const override { return session_; }
    bool open() const override { return closes == 0; }
    webhmi::http::WsSend send(std::string_view /*frame*/) override {
        ++sends;
        return webhmi::http::WsSend::kQueued;
    }
    webhmi::http::WsSend send_latest(std::string_view /*frame*/) override {
        ++sends;
        return webhmi::http::WsSend::kQueued;
    }
    void close(std::uint16_t code, std::string_view reason) override {
        ++closes;
        last_code   = code;
        last_reason = std::string(reason);
    }
    webhmi::http::WsConnectionStats stats() const override { return {}; }

    int closes              = 0;
    int sends               = 0;
    std::uint16_t last_code = 0;
    std::string last_reason;

private:
    const std::uint64_t session_;
};

}  // namespace

TEST_F(HubSessions, ASessionThatEndedIsAskedToCloseOnceWhileTheConnectionTakesItsTimeToEnd) {
    make_hub_with(sessions.options());
    const auto connection = std::make_shared<SlowToEnd>(7);
    hub->on_open(connection);  // alive: {} so the session is gone
    for (int i = 0; i < 4; ++i) {
        now += 1s;
        hub->on_tick();
    }
    EXPECT_EQ(connection->closes, 1);
    EXPECT_EQ(connection->last_code, ws_close::kPolicyViolation);
    EXPECT_EQ(connection->last_reason, "session ended");
    EXPECT_EQ(hub->counters().session_ended, 1U);
    hub->publish(frame(1));
    EXPECT_EQ(connection->sends, 0) << "a connection that is ending gets nothing more";
    hub->on_close(*connection, ws_close::kPolicyViolation, "session ended");
    EXPECT_EQ(hub->counters().connections, 0U);
}
