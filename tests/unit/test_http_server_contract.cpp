// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What every IHttpServer adapter has to do, the same tests run against each one (E5.3): the
// cpp-httplib adapter always, and the Mongoose one when it is built (-DWEBHMI_WITH_MONGOOSE=ON).
// An adapter that passes is one the rest of the project can be moved to without noticing; where
// they differ, it is in what these tests do not ask, and the ADR (docs/adr/0005) says so. The
// tests of one adapter in particular, which go further, stay in its own file.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

#include "tcp_client.h"
#include "webhmi/http/httplib_server.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"
#ifdef WEBHMI_TEST_MONGOOSE
#include "webhmi/http/mongoose_server.h"
#endif

using namespace std::chrono_literals;
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::TcpClient;
namespace http = webhmi::http;

namespace {

template <typename Adapter> class HttpServerContract : public ::testing::Test {
protected:
    // Small timeouts, so that what waits for one does not make the suite slow; the idle one is
    // the least that every adapter can count (cpp-httplib counts it in whole seconds).
    static http::ServerConfig config() {
        http::ServerConfig c;
        c.port             = 0;
        c.threads          = 2;
        c.max_connections  = 8;
        c.read_timeout_ms  = 400;
        c.write_timeout_ms = 400;
        c.idle_timeout_ms  = 1000;
        c.max_body_bytes   = 1000;
        return c;
    }

    void SetUp() override { server_ = std::make_unique<Adapter>(); }
    void TearDown() override { server_->stop(); }

    // The application: a few routes that each prove one thing.
    http::Dispatcher application() {
        return [this](const http::Request& request) -> http::Response {
            ++calls_;
            if (request.path == "/ping") {
                http::Response r;
                r.set_header("Content-Type", "text/plain");
                r.body = "pong";
                return r;
            }
            if (request.path.rfind("/inspect", 0) == 0) {
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    last_ = request;
                }
                http::Response r;
                r.status = 201;
                r.set_header("X-One", "1");
                r.set_header("X-Two", "two words");
                r.set_header("Content-Type", "text/plain");
                r.body = "made";
                return r;
            }
            if (request.path == "/nobody") {
                http::Response r;
                r.status = 204;
                return r;
            }
            if (request.path == "/slow") {
                const int now = ++in_flight_;
                int max       = max_in_flight_.load();
                while (now > max && !max_in_flight_.compare_exchange_weak(max, now)) {
                }
                std::this_thread::sleep_for(150ms);
                --in_flight_;
                return http::Response::json(200, R"({"slow":true})");
            }
            if (request.path == "/boom") {
                throw std::runtime_error("secret that must not reach the client");
            }
            return http::Response::error(404, "not_found", "no such route");
        };
    }

    bool start(const http::ServerConfig& c) {
        std::string error;
        const bool ok = server_->start(c, application(), &error);
        EXPECT_TRUE(ok) << error;
        return ok;
    }

    http::Request last() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return last_;
    }

    std::uint16_t port() const { return server_->port(); }

    std::unique_ptr<Adapter> server_;
    std::atomic<int> calls_{0};
    std::atomic<int> in_flight_{0};
    std::atomic<int> max_in_flight_{0};
    std::mutex mutex_;
    http::Request last_;
};

// A connection that is open and says nothing.
struct Idle {
    TcpClient client;
    bool open(std::uint16_t port) { return client.connect_to(port); }
};

using Adapters = ::testing::Types<http::HttplibServer
#ifdef WEBHMI_TEST_MONGOOSE
                                  ,
                                  http::MongooseServer
#endif
                                  >;

// Names the instantiations after the adapter ("HttpServerContract/Httplib.X") and not by index.
// It is also the third argument that clang's -Wpedantic wants of the macro (the variadic one).
struct AdapterName {
    template <typename T>
    static std::string GetName(int /*index*/) {
        if constexpr (std::is_same_v<T, http::HttplibServer>) {
            return "Httplib";
        }
#ifdef WEBHMI_TEST_MONGOOSE
        else if constexpr (std::is_same_v<T, http::MongooseServer>) {
            return "Mongoose";
        }
#endif
        else {
            static_assert(sizeof(T) == 0, "an adapter of the contract without a name");
        }
    }
};
TYPED_TEST_SUITE(HttpServerContract, Adapters, AdapterName);

}  // namespace

TYPED_TEST(HttpServerContract, StartsOnAFreePortAnswersAndStopsReleasingIt) {
    ASSERT_TRUE(this->start(this->config()));
    EXPECT_TRUE(this->server_->running());
    const std::uint16_t port = this->port();
    ASSERT_NE(port, 0) << "port 0 is any free one, and port() says which";
    const auto answer = http_exchange(port, "GET", "/ping");
    EXPECT_EQ(answer.status, 200);
    EXPECT_EQ(answer.body, "pong");
    EXPECT_EQ(answer.header("Content-Type"), "text/plain");

    this->server_->stop();
    EXPECT_FALSE(this->server_->running());
    EXPECT_EQ(http_exchange(port, "GET", "/ping").status, 0) << "nothing listens any more";
}

TYPED_TEST(HttpServerContract, TheRequestReachesTheDispatcherAsTheApplicationExpectsIt) {
    ASSERT_TRUE(this->start(this->config()));
    const auto answer = http_exchange(this->port(), "POST", "/inspect/a%2Fb?x=1&y=a%20b&x=2",
                                      "X-Custom: some value\r\n", "payload");
    ASSERT_EQ(answer.status, 201) << answer.raw;
    const http::Request r = this->last();
    EXPECT_EQ(r.method, http::Method::kPost);
    EXPECT_EQ(r.path, "/inspect/a%2Fb") << "the path as it came: still percent-encoded";
    EXPECT_EQ(r.query.at("x"), "1") << "the first of a repeated key wins";
    EXPECT_EQ(r.query.at("y"), "a b") << "the query is decoded";
    EXPECT_EQ(r.header("x-custom").value_or("<none>"), "some value")
        << "names compare as they must";
    EXPECT_EQ(r.header("X-CUSTOM").value_or("<none>"), "some value");
    EXPECT_EQ(r.body, "payload");
    EXPECT_EQ(r.remote_address, "127.0.0.1");
}

TYPED_TEST(HttpServerContract, TheResponseReachesTheClientWithItsStatusHeadersAndBody) {
    ASSERT_TRUE(this->start(this->config()));
    const auto answer = http_exchange(this->port(), "GET", "/inspect");
    EXPECT_EQ(answer.status, 201);
    EXPECT_EQ(answer.header("X-One"), "1");
    EXPECT_EQ(answer.header("X-Two"), "two words");
    EXPECT_EQ(answer.body, "made");
    EXPECT_EQ(answer.header("Content-Length"), "4");

    const auto none = http_exchange(this->port(), "GET", "/nobody");
    EXPECT_EQ(none.status, 204);
    EXPECT_TRUE(none.body.empty());
}

TYPED_TEST(HttpServerContract, ABodyOverTheLimitIsA413ThatTheDispatcherNeverSees) {
    ASSERT_TRUE(this->start(this->config()));
    const int before = this->calls_.load();
    const auto big   = http_exchange(this->port(), "POST", "/inspect", "", std::string(2000, 'x'));
    EXPECT_EQ(big.status, 413) << big.raw;
    EXPECT_NE(big.body.find("\"error\""), std::string::npos)
        << "with the one error shape of the API: " << big.body;
    EXPECT_EQ(this->calls_.load(), before) << "refused before the application saw it";

    const auto fits = http_exchange(this->port(), "POST", "/inspect", "", std::string(900, 'x'));
    EXPECT_EQ(fits.status, 201) << "a body within the limit goes through";
    EXPECT_EQ(this->last().body.size(), 900U);
}

TYPED_TEST(HttpServerContract, AQueryThatIsNotCorrectlyEncodedIsA400ThatTheDispatcherNeverSees) {
    ASSERT_TRUE(this->start(this->config()));
    const int before  = this->calls_.load();
    const auto answer = http_exchange(this->port(), "GET", "/inspect?a=%zz");
    EXPECT_EQ(answer.status, 400);
    EXPECT_EQ(this->calls_.load(), before);
}

TYPED_TEST(HttpServerContract, ADispatcherThatThrowsIsA500ThatSaysNothingAndTheServerGoesOn) {
    ASSERT_TRUE(this->start(this->config()));
    const auto answer = http_exchange(this->port(), "GET", "/boom");
    EXPECT_EQ(answer.status, 500);
    EXPECT_EQ(answer.body.find("secret"), std::string::npos)
        << "what threw is not shown: " << answer.body;
    EXPECT_EQ(http_exchange(this->port(), "GET", "/ping").status, 200) << "and it serves the next";
}

TYPED_TEST(HttpServerContract, NeverMoreRequestsAreServedAtOnceThanThreadsWereAskedFor) {
    http::ServerConfig c = this->config();
    c.threads            = 2;
    ASSERT_TRUE(this->start(c));
    std::vector<std::thread> clients;
    clients.reserve(6);
    std::atomic<int> ok{0};
    for (int i = 0; i < 6; ++i) {
        clients.emplace_back([&] {
            if (http_exchange(this->port(), "GET", "/slow", "", "", 5000).status == 200) {
                ++ok;
            }
        });
    }
    for (std::thread& t : clients) {
        t.join();
    }
    EXPECT_EQ(ok.load(), 6) << "all of them are served";
    EXPECT_LE(this->max_in_flight_.load(), 2) << "and never more than two at the same time";
    EXPECT_GE(this->max_in_flight_.load(), 1);
}

TYPED_TEST(HttpServerContract, ConnectionNumberNPlusOneIsClosedAtOnceAndTheOthersAreNot) {
    http::ServerConfig c = this->config();
    c.threads            = 2;
    c.max_connections    = 3;
    c.read_timeout_ms    = 5000;  // the idle connections must not time out during the test
    ASSERT_TRUE(this->start(c));
    Idle a;
    Idle b;
    Idle third;
    ASSERT_TRUE(a.open(this->port()));
    ASSERT_TRUE(b.open(this->port()));
    ASSERT_TRUE(third.open(this->port()));
    std::this_thread::sleep_for(200ms);  // let the server accept all three
    Idle over;
    ASSERT_TRUE(over.open(this->port())) << "the system accepts it; the server is what refuses";
    EXPECT_TRUE(over.client.peer_closes_within(1500)) << "connection N+1 is closed, not served";
    EXPECT_FALSE(a.client.peer_closes_within(150));
    EXPECT_FALSE(b.client.peer_closes_within(150));
    EXPECT_FALSE(third.client.peer_closes_within(150));
}

TYPED_TEST(HttpServerContract, StoppingLetsTheRequestInProgressFinish) {
    ASSERT_TRUE(this->start(this->config()));
    std::atomic<int> status{0};
    std::thread client(
        [&] { status = http_exchange(this->port(), "GET", "/slow", "", "", 5000).status; });
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (this->in_flight_.load() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_GE(this->in_flight_.load(), 1) << "the request is in the handler";
    this->server_->stop();
    client.join();
    EXPECT_EQ(status.load(), 200) << "a request that was being served is finished, not cut off";
}

TYPED_TEST(HttpServerContract, ATakenPortIsAnErrorThatNamesItAndDoesNotHarmTheOtherServer) {
    ASSERT_TRUE(this->start(this->config()));
    const std::uint16_t taken = this->port();

    TypeParam second;
    http::ServerConfig c = this->config();
    c.port               = taken;
    std::string error;
    EXPECT_FALSE(second.start(c, this->application(), &error));
    EXPECT_NE(error.find(std::to_string(taken)), std::string::npos) << error;
    EXPECT_FALSE(second.running());
    EXPECT_EQ(http_exchange(taken, "GET", "/ping").status, 200) << "the first is unharmed";
}

TYPED_TEST(HttpServerContract, StartingTwiceIsRefusedStoppingIsRepeatableAndItCanStartAgain) {
    ASSERT_TRUE(this->start(this->config()));
    std::string error;
    EXPECT_FALSE(this->server_->start(this->config(), this->application(), &error));
    EXPECT_NE(error.find("already"), std::string::npos) << error;
    EXPECT_EQ(http_exchange(this->port(), "GET", "/ping").status, 200)
        << "the first is undisturbed";

    this->server_->stop();
    this->server_->stop();
    EXPECT_FALSE(this->server_->running());
    ASSERT_TRUE(this->start(this->config())) << "and it can be started again";
    EXPECT_EQ(http_exchange(this->port(), "GET", "/ping").status, 200);
}

TYPED_TEST(HttpServerContract, AConfigurationThatCannotWorkIsRefusedAtStart) {
    http::ServerConfig c = this->config();
    c.threads            = 0;
    std::string error;
    EXPECT_FALSE(this->server_->start(c, this->application(), &error)) << "no thread";
    c.threads         = 4;
    c.max_connections = 2;
    EXPECT_FALSE(this->server_->start(c, this->application(), &error))
        << "fewer connections than threads";
    c      = this->config();
    c.host = "not an address";
    EXPECT_FALSE(this->server_->start(c, this->application(), &error)) << "an address that is not";
    EXPECT_FALSE(this->server_->start(this->config(), http::Dispatcher(), &error))
        << "no dispatcher";
    EXPECT_FALSE(this->server_->running());
}

TYPED_TEST(HttpServerContract, SeveralRequestsGoOverOneKeptAliveConnection) {
    ASSERT_TRUE(this->start(this->config()));
    TcpClient client;
    ASSERT_TRUE(client.connect_to(this->port()));
    const std::string request = "GET /ping HTTP/1.1\r\nHost: localhost\r\n\r\n";
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(client.send_all(request)) << i;
        const std::string raw = client.read_until_close(250);
        EXPECT_NE(raw.find("200"), std::string::npos) << i << ": " << raw;
        EXPECT_NE(raw.find("pong"), std::string::npos) << i;
    }
}

TYPED_TEST(HttpServerContract, ARequestThatAsksForTheConnectionToCloseGetsItClosed) {
    ASSERT_TRUE(this->start(this->config()));
    TcpClient client;
    ASSERT_TRUE(client.connect_to(this->port()));
    ASSERT_TRUE(
        client.send_all("GET /ping HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
    bool closed           = false;
    const std::string raw = client.read_until_close(1500, &closed);
    EXPECT_NE(raw.find("pong"), std::string::npos);
    EXPECT_TRUE(closed) << "it was asked to close after the answer";
    EXPECT_NE(raw.find("Connection: close"), std::string::npos)
        << "and the answer says that it will: " << raw;
}

TYPED_TEST(HttpServerContract, AnIdleConnectionIsClosedAfterTheIdleTimeoutAndNotBefore) {
    http::ServerConfig c = this->config();
    c.idle_timeout_ms    = 1000;
    ASSERT_TRUE(this->start(c));
    TcpClient client;
    ASSERT_TRUE(client.connect_to(this->port()));
    ASSERT_TRUE(client.send_all("GET /ping HTTP/1.1\r\nHost: localhost\r\n\r\n"));
    ASSERT_NE(client.read_until_close(200).find("pong"), std::string::npos);
    // Quiet from here: it may be kept for the idle time (an adapter may count it a little more
    // coarsely, never less) and it must not be kept for ever.
    EXPECT_FALSE(client.peer_closes_within(700)) << "not before the idle timeout";
    EXPECT_TRUE(client.peer_closes_within(4500)) << "and not after much more than it";
}

TYPED_TEST(HttpServerContract, AClientThatStopsHalfWayThroughARequestIsDisconnected) {
    http::ServerConfig c = this->config();
    c.read_timeout_ms    = 400;
    ASSERT_TRUE(this->start(c));
    TcpClient client;
    ASSERT_TRUE(client.connect_to(this->port()));
    ASSERT_TRUE(client.send_all(
        "POST /inspect HTTP/1.1\r\nHost: localhost\r\nContent-Length: 100\r\n\r\nabc"));
    EXPECT_TRUE(client.peer_closes_within(5000))
        << "a body that never comes does not hold it for ever";
    EXPECT_EQ(http_exchange(this->port(), "GET", "/ping").status, 200) << "and the server is fine";
}
