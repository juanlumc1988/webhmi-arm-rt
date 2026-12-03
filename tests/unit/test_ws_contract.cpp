// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// E4.1: what every implementation of the WebSocket layer has to do the same way, as one set of
// tests run against each: the in-memory fake, which the rest of the application is tested with, and
// the adapter of cpp-httplib, which serves the product. The fake is only worth having if it keeps
// the promises of the interface, and this is where it is held to them.
//
// The client of the real server is at the level of the bytes (ws_client.h), so what is checked is
// what a browser would see: the status of a refused upgrade, the Close frames and their codes.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "webhmi/http/fake_server.h"
#include "webhmi/http/httplib_server.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"
#include "ws_client.h"

namespace {

using namespace std::chrono_literals;

using webhmi::http::FakeHttpServer;
using webhmi::http::FakeWsClient;
using webhmi::http::HttplibServer;
using webhmi::http::IWsConnection;
using webhmi::http::IWsHandler;
using webhmi::http::Request;
using webhmi::http::Response;
using webhmi::http::ServerConfig;
using webhmi::http::WsAdmission;
using webhmi::http::WsSend;
using webhmi::testing_support::WsRawClient;
namespace ws_close = webhmi::http::ws_close;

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

// A handler that records what it is told, in order, and does what a test asks of it.
class Recorder final : public IWsHandler {
public:
    std::function<WsAdmission(const Request&)> admit_fn;
    std::function<void(IWsConnection&, std::string_view)> text_fn;

    WsAdmission admit(const Request& request) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            admitted_.push_back(request);
        }
        return admit_fn ? admit_fn(request) : WsAdmission::accepted();
    }
    void on_open(const std::shared_ptr<IWsConnection>& connection) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        events_.emplace_back("open");
        connections_.emplace_back(connection);
    }
    void on_text(IWsConnection& connection, std::string_view text) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            events_.push_back("text:" + std::string(text));
        }
        ++in_text_;
        if (text_fn) {
            try {
                text_fn(connection, text);
            } catch (...) {
                --in_text_;
                throw;
            }
        }
        --in_text_;
    }
    void on_close(IWsConnection& /*connection*/, std::uint16_t code,
                  std::string_view reason) override {
        if (in_text_.load() > 0) {
            overlapped_ = true;  // on_close called while an on_text had not returned
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        events_.push_back("close:" + std::to_string(code) + ":" + std::string(reason));
        closes_.push_back(code);
    }

    std::vector<std::string> events() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return events_;
    }
    std::size_t count(const std::string& prefix) const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<std::size_t>(
            std::count_if(events_.begin(), events_.end(), [&](const std::string& e) {
                return e.compare(0, prefix.size(), prefix) == 0;
            }));
    }
    std::shared_ptr<IWsConnection> connection(std::size_t i) const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return i < connections_.size() ? connections_[i] : nullptr;
    }
    Request admitted(std::size_t i) const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return i < admitted_.size() ? admitted_[i] : Request();
    }
    // True if on_close was ever called while an on_text of the same handler had not returned.
    bool overlapped() const { return overlapped_.load(); }
    std::size_t admissions() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return admitted_.size();
    }
    // The code of the close of the i-th connection that ended, or 0 if there is none.
    std::uint16_t close_code(std::size_t i) const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return i < closes_.size() ? closes_[i] : 0;
    }

private:
    std::atomic<int> in_text_{0};
    std::atomic<bool> overlapped_{false};
    mutable std::mutex mutex_;
    std::vector<std::string> events_;
    std::vector<std::shared_ptr<IWsConnection>> connections_;
    std::vector<Request> admitted_;
    std::vector<std::uint16_t> closes_;
};

// What a browser does, the same for both: connect, send, read, close, and see how it ended.
class Client {
public:
    virtual ~Client() = default;
    // 101 for an open connection, or the status the upgrade was refused with.
    virtual int status() const                                      = 0;
    virtual std::string refusal_header(std::string_view name) const = 0;
    virtual bool send_text(std::string_view text)                   = 0;
    virtual void send_binary()                                      = 0;
    virtual bool read_text(std::string* out, int timeout_ms)        = 0;
    virtual void close(std::uint16_t code, std::string_view reason) = 0;
    // The Close that the server sent, waiting for it; answers it as a browser does.
    virtual bool wait_for_close(int timeout_ms, std::uint16_t* code, std::string* reason) = 0;
};

class FakeClient final : public Client {
public:
    FakeClient(std::shared_ptr<FakeWsClient> client, Response refusal)
        : client_(std::move(client)), refusal_(std::move(refusal)) {}
    int status() const override { return client_ ? 101 : refusal_.status; }
    std::string refusal_header(std::string_view name) const override {
        const auto value = refusal_.header(name);
        return value ? std::string(*value) : std::string("<absent>");
    }
    bool send_text(std::string_view text) override { return client_->send_text(text); }
    void send_binary() override { client_->send_binary(); }
    bool read_text(std::string* out, int timeout_ms) override {
        return wait_for([&] { return client_->take(out); }, std::chrono::milliseconds(timeout_ms));
    }
    void close(std::uint16_t code, std::string_view reason) override {
        client_->close(code, reason);
    }
    bool wait_for_close(int timeout_ms, std::uint16_t* code, std::string* reason) override {
        return wait_for([&] { return client_->closed_by_server(code, reason); },
                        std::chrono::milliseconds(timeout_ms));
    }

private:
    std::shared_ptr<FakeWsClient> client_;
    Response refusal_;
};

class RawClient final : public Client {
public:
    RawClient(std::uint16_t port, const std::string& target, const std::string& extra_headers) {
        opened_ = raw_.open(port, target, &status_, &head_, extra_headers);
    }
    int status() const override { return status_; }
    std::string refusal_header(std::string_view name) const override {
        const std::string lower_head = lower(head_);
        const std::string key        = "\r\n" + lower(std::string(name)) + ":";
        const std::size_t at         = lower_head.find(key);
        if (at == std::string::npos) {
            return "<absent>";
        }
        const std::size_t start = at + key.size();
        const std::size_t end   = head_.find("\r\n", start);
        std::string value       = head_.substr(start, end - start);
        while (!value.empty() && value.front() == ' ') {
            value.erase(0, 1);
        }
        return value;
    }
    bool send_text(std::string_view text) override { return raw_.send_text(text); }
    void send_binary() override { raw_.send_frame(0x2, true, "\x01\x02"); }
    bool read_text(std::string* out, int timeout_ms) override {
        return raw_.read_text(out, timeout_ms);
    }
    void close(std::uint16_t code, std::string_view reason) override {
        raw_.send_close(code, reason);
    }
    bool wait_for_close(int timeout_ms, std::uint16_t* code, std::string* reason) override {
        if (!raw_.wait_for_close(timeout_ms)) {
            return false;
        }
        *code   = raw_.close_code();
        *reason = raw_.close_reason();
        return true;
    }

private:
    static std::string lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }
    WsRawClient raw_;
    bool opened_ = false;
    int status_  = 0;
    std::string head_;
};

webhmi::http::Dispatcher nothing_here() {
    return [](const Request&) { return Response::error(404, "not_found", "nothing here"); };
}

ServerConfig base_config() {
    ServerConfig c;
    c.port                 = 0;
    c.threads              = 2;
    c.max_connections      = 16;
    c.max_websockets       = 4;
    c.ws_max_message_bytes = 4096;
    c.ws_drain_interval_ms = 5;
    c.read_timeout_ms      = 2000;
    c.write_timeout_ms     = 2000;
    return c;
}

// ---- the two things under test, behind one face

struct FakeRig {
    static constexpr bool kLimitCodeIsExact = true;

    FakeHttpServer server;

    bool start(const std::shared_ptr<IWsHandler>& handler, const ServerConfig& config,
               std::string* error) {
        return server.set_websocket("/ws", handler, error) &&
               server.start(config, nothing_here(), error);
    }
    void stop() { server.stop(); }
    std::unique_ptr<Client> connect(const std::string& target            = "/ws",
                                    const webhmi::http::Headers& headers = {}) {
        Request request;
        request.remote_address     = "127.0.0.1";
        const std::size_t question = target.find('?');
        request.path               = target.substr(0, question);
        if (question != std::string::npos) {
            webhmi::http::parse_query(std::string_view(target).substr(question + 1),
                                      &request.query);
        }
        request.headers             = headers;
        FakeHttpServer::WsConnect c = server.connect_websocket(request);
        return std::make_unique<FakeClient>(std::move(c.client), std::move(c.refusal));
    }
    webhmi::http::WsServerStats stats() const { return server.ws_stats(); }
};

struct HttplibRig {
    // The library answers a limit it enforced itself with a Close of its own, and does not wait for
    // the peer's reply to report the connection's end: the code of on_close may be the peer's, or
    // 1006.
    static constexpr bool kLimitCodeIsExact = false;

    HttplibServer server;

    bool start(const std::shared_ptr<IWsHandler>& handler, const ServerConfig& config,
               std::string* error) {
        return server.set_websocket("/ws", handler, error) &&
               server.start(config, nothing_here(), error);
    }
    void stop() { server.stop(); }
    std::unique_ptr<Client> connect(const std::string& target            = "/ws",
                                    const webhmi::http::Headers& headers = {}) const {
        std::string extra;
        for (const auto& h : headers) {
            extra += h.first + ": " + h.second + "\r\n";
        }
        return std::make_unique<RawClient>(server.port(), target, extra);
    }
    webhmi::http::WsServerStats stats() const { return server.ws_stats(); }
};

struct RigName {
    template <typename T> static std::string GetName(int /*index*/) {
        return std::is_same_v<T, FakeRig> ? "Fake" : "Httplib";
    }
};

template <typename Rig> class WsContract : public ::testing::Test {
protected:
    void SetUp() override { handler = std::make_shared<Recorder>(); }
    void TearDown() override { rig.stop(); }

    bool start(const ServerConfig& config) {
        std::string error;
        const bool ok = rig.start(handler, config, &error);
        EXPECT_TRUE(ok) << error;
        return ok;
    }
    bool start() { return start(base_config()); }

    // Waits for the handler to have been told of `n` connections opening, and ending.
    bool opened(std::size_t n) {
        return wait_for([&] { return handler->count("open") >= n; }, 3000ms);
    }
    bool ended(std::size_t n) {
        return wait_for([&] { return handler->count("close:") >= n; }, 5000ms);
    }

    Rig rig;
    std::shared_ptr<Recorder> handler;
};

using Rigs = ::testing::Types<FakeRig, HttplibRig>;
TYPED_TEST_SUITE(WsContract, Rigs, RigName);

}  // namespace

TYPED_TEST(WsContract, AnUpgradeBecomesAConnectionAndTheHandlerIsToldInOrder) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));

    ASSERT_TRUE(client->send_text("one"));
    ASSERT_TRUE(client->send_text("two"));
    ASSERT_TRUE(wait_for([&] { return this->handler->count("text:") >= 2; }, 3000ms));
    client->close(ws_close::kNormal, "bye");
    ASSERT_TRUE(this->ended(1));

    const std::vector<std::string> events = this->handler->events();
    ASSERT_EQ(events.size(), 4U) << "open, two messages, one close";
    EXPECT_EQ(events[0], "open");
    EXPECT_EQ(events[1], "text:one");
    EXPECT_EQ(events[2], "text:two");
    EXPECT_EQ(events[3], "close:1000:bye") << "the peer's code and reason";
}

TYPED_TEST(WsContract, TextGoesBothWaysWithItsCharactersIntact) {
    ASSERT_TRUE(this->start());
    this->handler->text_fn = [](IWsConnection& c, std::string_view text) { c.send(text); };
    const auto client      = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(client->send_text("h\xC3\xA9llo \xE2\x82\xAC \xF0\x9F\x98\x80 {\"k\":1}"));
    std::string back;
    ASSERT_TRUE(client->read_text(&back, 3000));
    EXPECT_EQ(back, "h\xC3\xA9llo \xE2\x82\xAC \xF0\x9F\x98\x80 {\"k\":1}");
}

TYPED_TEST(WsContract, WhatTheApplicationSendsArrivesInTheOrderItWasSent) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));
    const std::shared_ptr<IWsConnection> connection = this->handler->connection(0);
    for (int i = 0; i < 100; ++i) {
        ASSERT_EQ(connection->send("m" + std::to_string(i)), WsSend::kQueued) << i;
    }
    for (int i = 0; i < 100; ++i) {
        std::string got;
        ASSERT_TRUE(client->read_text(&got, 3000)) << i;
        EXPECT_EQ(got, "m" + std::to_string(i));
    }
}

TYPED_TEST(WsContract, ALatestMessageEndsUpDeliveredAndNothingOlderComesAfterIt) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));
    const std::shared_ptr<IWsConnection> connection = this->handler->connection(0);
    for (int i = 0; i < 300; ++i) {
        const WsSend result = connection->send_latest(std::to_string(i));
        ASSERT_TRUE(result == WsSend::kQueued || result == WsSend::kReplaced) << i;
    }
    int last = -1;
    for (;;) {
        std::string got;
        ASSERT_TRUE(client->read_text(&got, 3000))
            << "the last (299) never arrived, after " << last;
        const int value = std::stoi(got);
        EXPECT_GT(value, last) << "a message older than one already seen";
        last = value;
        if (value == 299) {
            break;
        }
    }
    // A message is counted as sent after it was written, so the client can have it before the count
    // does: the count is waited for, not read.
    EXPECT_TRUE(wait_for([&] { return connection->stats().messages_sent >= 1; }, 3000ms));
}

TYPED_TEST(WsContract, TheApplicationCanCloseAndTheClientSeesWhy) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));
    const std::shared_ptr<IWsConnection> connection = this->handler->connection(0);
    EXPECT_TRUE(connection->open());
    connection->close(ws_close::kPolicyViolation, "too slow");

    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->wait_for_close(5000, &code, &reason));
    EXPECT_EQ(code, ws_close::kPolicyViolation);
    EXPECT_EQ(reason, "too slow");
    ASSERT_TRUE(this->ended(1));
    EXPECT_EQ(this->handler->events().back(), "close:1008:too slow") << "the handler's own code";
    EXPECT_FALSE(connection->open());
    EXPECT_EQ(connection->send("late"), WsSend::kClosed);
    EXPECT_EQ(connection->send_latest("late"), WsSend::kClosed);
}

TYPED_TEST(WsContract, WhatWasQueuedBeforeACloseIsWrittenBeforeIt) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));
    const std::shared_ptr<IWsConnection> connection = this->handler->connection(0);
    connection->send("last words");
    connection->close(ws_close::kNormal, "done");
    std::string got;
    ASSERT_TRUE(client->read_text(&got, 3000));
    EXPECT_EQ(got, "last words");
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->wait_for_close(5000, &code, &reason));
    EXPECT_EQ(code, ws_close::kNormal);
}

TYPED_TEST(WsContract, ClosingTwiceCountsTheFirst) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect();
    ASSERT_TRUE(this->opened(1));
    const std::shared_ptr<IWsConnection> connection = this->handler->connection(0);
    connection->close(ws_close::kNormal, "first");
    connection->close(ws_close::kPolicyViolation, "second");
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->wait_for_close(5000, &code, &reason));
    EXPECT_EQ(reason, "first");
    ASSERT_TRUE(this->ended(1));
    EXPECT_EQ(this->handler->count("close:"), 1U) << "on_close once";
}

TYPED_TEST(WsContract, ACloseFromInsideTheHandlerIsDeliveredOnceAndAfterTheCallbackReturns) {
    ASSERT_TRUE(this->start());
    this->handler->text_fn = [](IWsConnection& c, std::string_view text) {
        if (text == "close me") {
            c.close(ws_close::kNormal, "asked to");
        }
    };
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(client->send_text("close me"));
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->wait_for_close(5000, &code, &reason));
    ASSERT_TRUE(this->ended(1));
    const std::vector<std::string> events = this->handler->events();
    ASSERT_EQ(events.size(), 3U);
    EXPECT_EQ(events[1], "text:close me");
    EXPECT_EQ(events[2], "close:1000:asked to") << "after the text it was asked in";
    EXPECT_FALSE(this->handler->overlapped()) << "on_close was called from inside on_text";
}

TYPED_TEST(WsContract, AnUpgradeTheHandlerRefusesIsAnOrdinaryResponse) {
    ASSERT_TRUE(this->start());
    this->handler->admit_fn = [](const Request&) {
        return WsAdmission::refused(Response::error(401, "unauthorized", "who are you"));
    };
    const auto client = this->rig.connect();
    EXPECT_EQ(client->status(), 401);
    EXPECT_EQ(this->handler->count("open"), 0U);
    EXPECT_EQ(this->rig.stats().refused_by_app, 1U);
    EXPECT_EQ(this->rig.stats().accepted, 0U);
}

TYPED_TEST(WsContract, ADecisionOfTheHandlerAboutWhoseConnectionItIsReachesTheConnection) {
    ASSERT_TRUE(this->start());
    // The session is whatever the request says it is: the connections made one after the other,
    // and the ones made together, each get the one of its own upgrade.
    this->handler->admit_fn = [](const Request& request) {
        const auto who = request.header("X-Session");
        return WsAdmission::accepted(who ? std::stoull(std::string(*who)) : 0);
    };
    const auto a = this->rig.connect("/ws", {{"X-Session", "41"}});
    const auto b = this->rig.connect("/ws", {{"X-Session", "42"}});
    const auto c = this->rig.connect("/ws");
    ASSERT_EQ(a->status(), 101);
    ASSERT_EQ(b->status(), 101);
    ASSERT_EQ(c->status(), 101);
    ASSERT_TRUE(this->opened(3));
    std::multiset<std::uint64_t> sessions;
    for (std::size_t i = 0; i < 3; ++i) {
        sessions.insert(this->handler->connection(i)->session());
    }
    EXPECT_EQ(sessions, (std::multiset<std::uint64_t>{0, 41, 42}));
}

TYPED_TEST(WsContract, TheHandlerSeesTheUpgradeRequestAsTheApplicationSeesAnyRequest) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect("/ws?room=a&n=2", {{"X-Test", "yes"}});
    ASSERT_EQ(client->status(), 101);
    ASSERT_EQ(this->handler->admissions(), 1U);
    const Request seen = this->handler->admitted(0);
    EXPECT_EQ(seen.path, "/ws");
    ASSERT_EQ(seen.query.count("room"), 1U);
    EXPECT_EQ(seen.query.at("room"), "a");
    EXPECT_EQ(seen.query.at("n"), "2");
    EXPECT_EQ(seen.header("X-Test").value_or("<absent>"), "yes");
    EXPECT_EQ(seen.method, webhmi::http::Method::kGet);
}

TYPED_TEST(WsContract, APathThatIsNotTheEndpointIsNotUpgraded) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect("/somewhere-else");
    EXPECT_EQ(client->status(), 404);
    EXPECT_EQ(this->handler->admissions(), 0U)
        << "the handler is not asked about what is not its path";
}

TYPED_TEST(WsContract, ConnectionsAreAdmittedUpToTheMostAndTheNextIsAnswered503) {
    ServerConfig config   = base_config();
    config.max_websockets = 2;
    ASSERT_TRUE(this->start(config));
    const auto a = this->rig.connect();
    const auto b = this->rig.connect();
    ASSERT_EQ(a->status(), 101);
    ASSERT_EQ(b->status(), 101);
    ASSERT_TRUE(this->opened(2));

    const auto c = this->rig.connect();
    EXPECT_EQ(c->status(), 503);
    EXPECT_NE(c->refusal_header("Retry-After"), "<absent>") << "a client is told when to try again";
    EXPECT_EQ(this->rig.stats().refused_by_cap, 1U);
    EXPECT_EQ(this->rig.stats().open, 2U);
    EXPECT_EQ(this->handler->count("open"), 2U) << "the handler never heard of the third";

    // A place given back is a place again.
    a->close(ws_close::kNormal, "");
    ASSERT_TRUE(this->ended(1));
    ASSERT_TRUE(wait_for([&] { return this->rig.stats().open == 1U; }, 3000ms));
    const auto d = this->rig.connect();
    EXPECT_EQ(d->status(), 101);
}

TYPED_TEST(WsContract, AMessageBiggerThanTheLimitEndsTheConnectionWith1009) {
    ServerConfig config         = base_config();
    config.ws_max_message_bytes = 64;
    ASSERT_TRUE(this->start(config));
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));
    client->send_text(std::string(200, 'x'));

    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->wait_for_close(5000, &code, &reason));
    EXPECT_EQ(code, ws_close::kTooBig);
    ASSERT_TRUE(this->ended(1));
    EXPECT_EQ(this->handler->count("text:"), 0U) << "the message never reached the handler";
    if (TypeParam::kLimitCodeIsExact) {
        EXPECT_EQ(this->handler->close_code(0), ws_close::kTooBig);
    } else {
        EXPECT_TRUE(this->handler->close_code(0) == ws_close::kTooBig ||
                    this->handler->close_code(0) == ws_close::kAbnormal)
            << this->handler->close_code(0);
    }
}

TYPED_TEST(WsContract, AMessageThatIsNotTextEndsTheConnectionWith1003) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));
    client->send_binary();
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->wait_for_close(5000, &code, &reason));
    EXPECT_EQ(code, ws_close::kUnsupportedData);
    ASSERT_TRUE(this->ended(1));
    EXPECT_EQ(this->handler->close_code(0), ws_close::kUnsupportedData);
}

TYPED_TEST(WsContract, TextThatIsNotUtf8EndsTheConnectionWith1007AndIsNeverGivenToTheHandler) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));
    client->send_text(std::string("\xC3\x28 not utf-8", 12));
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(client->wait_for_close(5000, &code, &reason));
    EXPECT_EQ(code, ws_close::kInvalidPayload);
    ASSERT_TRUE(this->ended(1));
    EXPECT_EQ(this->handler->count("text:"), 0U);
}

TYPED_TEST(WsContract, AHandlerThatThrowsEndsItsConnectionAndNoOther) {
    ASSERT_TRUE(this->start());
    this->handler->text_fn = [](IWsConnection& c, std::string_view text) {
        if (text == "boom") {
            throw 42;
        }
        c.send(text);
    };
    const auto bad  = this->rig.connect();
    const auto good = this->rig.connect();
    ASSERT_EQ(bad->status(), 101);
    ASSERT_EQ(good->status(), 101);
    bad->send_text("boom");
    std::uint16_t code = 0;
    std::string reason;
    ASSERT_TRUE(bad->wait_for_close(5000, &code, &reason));
    EXPECT_EQ(code, ws_close::kInternalError);

    ASSERT_TRUE(good->send_text("still here"));
    std::string back;
    ASSERT_TRUE(good->read_text(&back, 3000));
    EXPECT_EQ(back, "still here");
}

TYPED_TEST(WsContract, ASendBiggerThanTheLimitIsRefusedAndTheConnectionCarriesOn) {
    ServerConfig config      = base_config();
    config.ws_max_send_bytes = 100;
    ASSERT_TRUE(this->start(config));
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));
    const std::shared_ptr<IWsConnection> connection = this->handler->connection(0);
    EXPECT_EQ(connection->send(std::string(101, 'x')), WsSend::kTooLarge);
    EXPECT_EQ(connection->send("small"), WsSend::kQueued);
    std::string got;
    ASSERT_TRUE(client->read_text(&got, 3000));
    EXPECT_EQ(got, "small");
    EXPECT_EQ(connection->stats().messages_refused, 1U);
}

TYPED_TEST(WsContract, EveryConnectionHasItsOwnIdAndKnowsWhereItCameFrom) {
    ASSERT_TRUE(this->start());
    const auto a = this->rig.connect();
    const auto b = this->rig.connect();
    ASSERT_TRUE(this->opened(2));
    const auto ca = this->handler->connection(0);
    const auto cb = this->handler->connection(1);
    EXPECT_NE(ca->id(), cb->id());
    EXPECT_FALSE(ca->remote_address().empty());
    EXPECT_EQ(ca->remote_address(), "127.0.0.1");
}

TYPED_TEST(WsContract, StoppingTheServerEndsEveryConnectionWith1001AndTellsTheHandlerOnce) {
    ASSERT_TRUE(this->start());
    const auto a = this->rig.connect();
    const auto b = this->rig.connect();
    ASSERT_EQ(a->status(), 101);
    ASSERT_EQ(b->status(), 101);
    ASSERT_TRUE(this->opened(2));

    // stop() ends the connections and returns when they have. A real client has to answer the
    // Close for that to be quick, so it is read meanwhile, as a browser reads.
    std::thread stopper([&] { this->rig.stop(); });
    std::uint16_t code_a = 0;
    std::uint16_t code_b = 0;
    std::string reason;
    EXPECT_TRUE(a->wait_for_close(5000, &code_a, &reason));
    EXPECT_TRUE(b->wait_for_close(5000, &code_b, &reason));
    stopper.join();
    EXPECT_EQ(code_a, ws_close::kGoingAway);
    EXPECT_EQ(code_b, ws_close::kGoingAway);
    EXPECT_EQ(this->handler->count("close:1001"), 2U);
    EXPECT_EQ(this->handler->count("close:"), 2U) << "once each";
}

TYPED_TEST(WsContract, ATextThatArrivesAfterTheEndIsNotGivenToTheHandler) {
    ASSERT_TRUE(this->start());
    const auto client = this->rig.connect();
    ASSERT_EQ(client->status(), 101);
    ASSERT_TRUE(this->opened(1));
    client->close(ws_close::kNormal, "");
    ASSERT_TRUE(this->ended(1));
    client->send_text(
        "too late");  // may or may not be accepted by the client: never reaches the handler
    std::this_thread::sleep_for(50ms);
    EXPECT_EQ(this->handler->count("text:"), 0U);
    EXPECT_EQ(this->handler->events().back().compare(0, 6, "close:"), 0)
        << "close is the last thing";
}

TYPED_TEST(WsContract, ARestartedServerServesTheSameEndpointAgain) {
    ASSERT_TRUE(this->start());
    {
        const auto client = this->rig.connect();
        ASSERT_EQ(client->status(), 101);
        ASSERT_TRUE(this->opened(1));
    }
    this->rig.stop();
    std::string error;
    ASSERT_TRUE(this->rig.server.start(base_config(), nothing_here(), &error)) << error;
    const auto again = this->rig.connect();
    EXPECT_EQ(again->status(), 101);
}

TYPED_TEST(WsContract, AnEndpointWithNoRoomForConnectionsIsRefusedAtStart) {
    ServerConfig config   = base_config();
    config.max_websockets = 0;
    std::string error;
    EXPECT_FALSE(this->rig.start(this->handler, config, &error));
    EXPECT_NE(error.find("max_websockets"), std::string::npos) << error;
}

TYPED_TEST(WsContract, TheEndpointIsSetWhileTheServerIsStoppedAndCanBeReplacedOrRemoved) {
    ASSERT_TRUE(this->start());
    std::string error;
    EXPECT_FALSE(this->rig.server.set_websocket("/other", this->handler, &error))
        << "while running";
    EXPECT_NE(error.find("stopped"), std::string::npos) << error;
    this->rig.stop();
    EXPECT_FALSE(this->rig.server.set_websocket("relative", this->handler, &error))
        << "an absolute path";

    // Replaced: the new path and the new handler serve, and the old path no longer does.
    const auto second = std::make_shared<Recorder>();
    ASSERT_TRUE(this->rig.server.set_websocket("/other", second, &error)) << error;
    ASSERT_TRUE(this->rig.server.start(base_config(), nothing_here(), &error)) << error;
    EXPECT_EQ(this->rig.connect("/ws")->status(), 404);
    EXPECT_EQ(this->rig.connect("/other")->status(), 101);
    EXPECT_TRUE(wait_for([&] { return second->count("open") == 1; }, 3000ms));
    EXPECT_EQ(this->handler->count("open"), 0U) << "not the first handler";

    // Removed: nothing is upgraded at all, and no room for WebSockets is needed.
    this->rig.stop();
    ASSERT_TRUE(this->rig.server.set_websocket("/other", nullptr, &error)) << error;
    ServerConfig none   = base_config();
    none.max_websockets = 0;
    ASSERT_TRUE(this->rig.server.start(none, nothing_here(), &error)) << error;
    EXPECT_EQ(this->rig.connect("/other")->status(), 404);
}
