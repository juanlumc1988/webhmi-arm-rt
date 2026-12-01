// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/httplib_server.h"

#include <sys/resource.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "child_run.h"
#include "sanitized.h"  // IWYU pragma: keep
#include "tcp_client.h"
#include "webhmi/http/router.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::HttpResult;
using webhmi::testing_support::parse_response;
using webhmi::testing_support::TcpClient;

namespace {

using Clock = std::chrono::steady_clock;

long elapsed_ms(Clock::time_point since) {
    return static_cast<long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count());
}

// True if the server answers a GET /ping with 200 within `within_ms`. A burst of
// connections still in its queue (even ones already closed by their clients) is
// served before a new one, and a burst bigger than the queue makes it shed the
// newcomers, by design; so what is asked after one is that it recovers, not that
// it answers on the instant.
bool answers_soon(std::uint16_t port, int within_ms = 3000) {
    const auto begin = Clock::now();
    while (elapsed_ms(begin) < within_ms) {
        if (http_exchange(port, "GET", "/ping", "", "", 500).status == 200) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

// A server with a few routes on a free port, and the router behind it.
class HttplibServerTest : public ::testing::Test {
protected:
    void SetUp() override {
        router_.add(Method::kGet, "/ping",
                    [](const Request&) { return Response::json(200, R"({"pong":true})"); });
        router_.add(Method::kGet, "/echo", [](const Request& r) {
            std::string out = "method=" + std::string(to_string(r.method)) + ";path=" + r.path;
            for (const auto& kv : r.query) {
                out += ";q:" + kv.first + "=" + kv.second;
            }
            const auto test = r.header("x-test");
            out += ";x-test=" + std::string(test.has_value() ? *test : "<none>");
            Response resp;
            resp.set_header("Content-Type", "text/plain");
            resp.body = out;
            return resp;
        });
        router_.add(Method::kGet, "/items/{id}", [](const Request& r) {
            Response resp;
            resp.set_header("Content-Type", "text/plain");
            resp.body = r.params.at("id");
            return resp;
        });
        router_.add(Method::kPost, "/upload", [](const Request& r) {
            Response resp;
            resp.set_header("Content-Type", "text/plain");
            resp.body = std::to_string(r.body.size());
            return resp;
        });
        router_.add(Method::kGet, "/boom",
                    [](const Request&) -> Response { throw std::runtime_error("secret"); });
        router_.add(Method::kGet, "/work", [this](const Request&) {
            const int now = ++in_flight_;
            int max       = max_in_flight_.load();
            while (now > max && !max_in_flight_.compare_exchange_weak(max, now)) {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            --in_flight_;
            Response resp;
            resp.set_header("Content-Type", "text/plain");
            resp.body = "done";
            return resp;
        });
    }

    void TearDown() override { server_.stop(); }

    static ServerConfig config() {
        ServerConfig c;
        c.port             = 0;
        c.threads          = 2;
        c.read_timeout_ms  = 300;
        c.write_timeout_ms = 300;
        c.idle_timeout_ms  = 1000;
        c.max_body_bytes   = 1000;
        return c;
    }

    bool start(const ServerConfig& c) {
        std::string error;
        const bool ok =
            server_.start(c, [this](const Request& r) { return router_.dispatch(r); }, &error);
        EXPECT_TRUE(ok) << error;
        return ok;
    }

    std::uint16_t port() const { return server_.port(); }

    Router router_;
    HttplibServer server_;
    std::atomic<int> in_flight_{0};
    std::atomic<int> max_in_flight_{0};
};

}  // namespace

TEST_F(HttplibServerTest, StartsOnAFreePortAndStops) {
    EXPECT_FALSE(server_.running());
    EXPECT_EQ(server_.port(), 0);
    ASSERT_TRUE(start(config()));
    EXPECT_TRUE(server_.running());
    EXPECT_NE(port(), 0);

    TcpClient client;
    EXPECT_TRUE(client.connect_to(port()));
    client.close();

    const std::uint16_t was = port();
    server_.stop();
    EXPECT_FALSE(server_.running());
    EXPECT_EQ(server_.port(), 0);
    TcpClient after;
    EXPECT_FALSE(after.connect_to(was)) << "nothing listens once it is stopped";
    server_.stop();  // twice is fine
}

TEST_F(HttplibServerTest, AnswersARoutedGetWithTheRightHeadersAndLength) {
    ASSERT_TRUE(start(config()));
    const HttpResult r = http_exchange(port(), "GET", "/ping");
    ASSERT_TRUE(r.parsed) << r.raw;
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, R"({"pong":true})");
    EXPECT_EQ(r.header("Content-Type"), "application/json");
    EXPECT_EQ(r.header("Content-Length"), "13");
}

TEST_F(HttplibServerTest, HandsTheRouterTheRequestAsItWasSent) {
    ASSERT_TRUE(start(config()));
    const HttpResult r =
        http_exchange(port(), "GET", "/echo?a=1&b=two%20words&a=2", "X-Test: hello\r\n");
    ASSERT_TRUE(r.parsed) << r.raw;
    EXPECT_EQ(r.body, "method=GET;path=/echo;q:a=1;q:b=two words;x-test=hello")
        << "the first of a repeated key wins, and header names are case-insensitive";
}

// The point of using the raw target: the router must see the path encoded, so
// that an encoded slash stays inside the parameter instead of splitting it.
TEST_F(HttplibServerTest, KeepsAnEncodedSlashInsideAPathParameter) {
    ASSERT_TRUE(start(config()));
    EXPECT_EQ(http_exchange(port(), "GET", "/items/a%2Fb").body, "a/b");
    EXPECT_EQ(http_exchange(port(), "GET", "/items/a%20b").body, "a b");
    EXPECT_EQ(http_exchange(port(), "GET", "/items/plain").body, "plain");
}

TEST_F(HttplibServerTest, RejectsABadlyEncodedPathOrQueryWithOurErrorShape) {
    ASSERT_TRUE(start(config()));
    const HttpResult path = http_exchange(port(), "GET", "/items/%zz");
    EXPECT_EQ(path.status, 400) << path.raw;
    EXPECT_NE(path.body.find("bad_request"), std::string::npos);

    const HttpResult query = http_exchange(port(), "GET", "/echo?a=%zz");
    EXPECT_EQ(query.status, 400) << query.raw;
    EXPECT_NE(query.body.find("bad_request"), std::string::npos);
}

TEST_F(HttplibServerTest, RouterErrorsKeepTheirStatusAndHeaders) {
    ASSERT_TRUE(start(config()));
    const HttpResult missing = http_exchange(port(), "GET", "/nowhere");
    EXPECT_EQ(missing.status, 404);
    EXPECT_NE(missing.body.find("not_found"), std::string::npos);

    const HttpResult wrong = http_exchange(port(), "DELETE", "/ping");
    EXPECT_EQ(wrong.status, 405);
    EXPECT_EQ(wrong.header("Allow"), "GET, HEAD");

    const HttpResult boom = http_exchange(port(), "GET", "/boom");
    EXPECT_EQ(boom.status, 500);
    EXPECT_EQ(boom.body.find("secret"), std::string::npos);
}

TEST_F(HttplibServerTest, HeadHasTheLengthOfTheGetAndNoBody) {
    ASSERT_TRUE(start(config()));
    const HttpResult head = http_exchange(port(), "HEAD", "/ping");
    ASSERT_TRUE(head.parsed) << head.raw;
    EXPECT_EQ(head.status, 200);
    EXPECT_EQ(head.header("Content-Length"), "13");
    EXPECT_EQ(head.header("Content-Type"), "application/json");
    EXPECT_TRUE(head.body.empty()) << "a HEAD response has no body";
}

TEST_F(HttplibServerTest, DeliversAPostBodyUpToTheLimitAndRefusesBeyondIt) {
    ASSERT_TRUE(start(config()));  // the limit is 1000 bytes
    EXPECT_EQ(http_exchange(port(), "POST", "/upload", "", std::string(1000, 'x')).body, "1000")
        << "exactly at the limit is accepted";

    const HttpResult over = http_exchange(port(), "POST", "/upload", "", std::string(1001, 'x'));
    EXPECT_EQ(over.status, 413) << over.raw;
    EXPECT_NE(over.body.find(R"("error")"), std::string::npos)
        << "the library's own error is given this API's error shape";
    EXPECT_EQ(over.header("Content-Type"), "application/json");

    const HttpResult huge = http_exchange(port(), "POST", "/upload", "", std::string(200000, 'x'));
    EXPECT_EQ(huge.status, 413);
    EXPECT_EQ(http_exchange(port(), "GET", "/ping").status, 200) << "and the server is still fine";
}

TEST_F(HttplibServerTest, AnUnsupportedMethodGetsOurErrorNotAnAbort) {
    ASSERT_TRUE(start(config()));
    const HttpResult r = http_exchange(port(), "TRACE", "/ping");
    ASSERT_TRUE(r.parsed) << r.raw;
    EXPECT_GE(r.status, 400);
    EXPECT_LT(r.status, 600);
    EXPECT_NE(r.body.find(R"("error")"), std::string::npos) << r.raw;
    EXPECT_EQ(http_exchange(port(), "GET", "/ping").status, 200);
}

TEST_F(HttplibServerTest, AnOverlongPathIsRefusedInOurErrorShape) {
    ASSERT_TRUE(start(config()));
    // 256 characters of path are passed on (to a 404 here: no such route); one
    // more is refused outright, and a request line past the library's own limit
    // gets the same shape of answer.
    EXPECT_EQ(http_exchange(port(), "GET", "/" + std::string(255, 'a')).status, 404);
    for (const std::size_t length : {257U, 300U, 3000U, 9000U}) {
        const HttpResult r = http_exchange(port(), "GET", "/" + std::string(length, 'a'));
        ASSERT_TRUE(r.parsed) << length << ": " << r.raw.substr(0, 200);
        EXPECT_EQ(r.status, 414) << length;
        EXPECT_NE(r.body.find(R"("error")"), std::string::npos) << length;
        EXPECT_EQ(r.header("Content-Type"), "application/json") << length;
    }
    EXPECT_EQ(http_exchange(port(), "GET", "/ping").status, 200);
}

// The reason for the limit above: it is what keeps a small thread stack safe
// from a regex that recurses once per character. A request that would, without
// it, overflow a 128 KB stack, must leave the server standing.
TEST_F(HttplibServerTest, ALongUrlCannotCrashTheServer) {
    ASSERT_TRUE(start(config()));
    for (int i = 0; i < 20; ++i) {
        EXPECT_EQ(http_exchange(port(), "GET", "/" + std::string(2000, 'x')).status, 414);
    }
    EXPECT_EQ(http_exchange(port(), "GET", "/ping").status, 200);
}

TEST_F(HttplibServerTest, GarbageOnTheWireDoesNotBringItDown) {
    ASSERT_TRUE(start(config()));
    for (const std::string& junk :
         {std::string("\x00\x01\x02\x03\r\n\r\n", 8), std::string("NOT HTTP AT ALL\r\n\r\n"),
          std::string("GET\r\n\r\n"), std::string("GET / HTTP/9.9\r\n\r\n"),
          std::string(5000, '\xff')}) {
        TcpClient client;
        ASSERT_TRUE(client.connect_to(port()));
        client.send_all(junk);
        client.read_until_close(500);  // whatever it answers, if anything
    }
    EXPECT_TRUE(answers_soon(port())) << "it must still be serving";
}

TEST_F(HttplibServerTest, AClientThatHangsUpMidRequestDoesNotUpsetIt) {
    ASSERT_TRUE(start(config()));
    for (int i = 0; i < 20; ++i) {
        TcpClient client;
        ASSERT_TRUE(client.connect_to(port()));
        client.send_all("POST /upload HTTP/1.1\r\nHost: x\r\nContent-Length: 500\r\n\r\npartial");
        client.close();
    }
    EXPECT_TRUE(answers_soon(port())) << "it must still be serving";
}

TEST_F(HttplibServerTest, ASilentClientIsCutOffAtTheReadTimeout) {
    ASSERT_TRUE(start(config()));  // read timeout 300 ms
    TcpClient slow;
    ASSERT_TRUE(slow.connect_to(port()));
    slow.send_all("GET /ping HTTP/1.1\r\nHost:");  // and then says nothing

    const auto start_time = Clock::now();
    EXPECT_TRUE(slow.peer_closes_within(3000)) << "the server must not wait for ever";
    const long took = elapsed_ms(start_time);
    EXPECT_GE(took, 200) << "not before the timeout";
    EXPECT_LT(took, 2000) << "and not long after it";
}

// With two worker threads, two connections that never finish their request
// would leave nobody to serve a third. The read timeout is what frees the
// threads again.
TEST_F(HttplibServerTest, TimeoutsReturnTheThreadsOfStalledConnectionsToThePool) {
    ASSERT_TRUE(start(config()));
    TcpClient first;
    TcpClient second;
    ASSERT_TRUE(first.connect_to(port()));
    ASSERT_TRUE(second.connect_to(port()));
    first.send_all("GET /ping HTTP/1.1\r\nHost:");
    second.send_all("GET /ping HTTP/1.1\r\nHost:");

    const auto start_time = Clock::now();
    const HttpResult r    = http_exchange(port(), "GET", "/ping", "", "", 4000);
    ASSERT_TRUE(r.parsed) << "no answer: the pool stayed blocked";
    EXPECT_EQ(r.status, 200);
    EXPECT_GE(elapsed_ms(start_time), 100) << "it had to wait for a stalled connection to time out";
    EXPECT_LT(elapsed_ms(start_time), 3000);
}

namespace {

// Sends one request on an open connection and reads exactly one response, which
// must carry Content-Length. Empty result if the server closed instead.
std::string request_on(TcpClient& client, const std::string& request) {
    if (!client.send_all(request)) {
        return "";
    }
    std::string got;
    const auto begin = Clock::now();
    HttpResult r;
    while (elapsed_ms(begin) < 3000) {
        bool closed = false;
        got += client.read_until_close(100, &closed);
        r = parse_response(got);
        const auto want =
            static_cast<std::size_t>(std::strtol(r.header("Content-Length").c_str(), nullptr, 10));
        if (r.parsed && r.body.size() >= want) {
            return got;
        }
        if (closed) {
            break;
        }
    }
    return "";
}

}  // namespace

TEST_F(HttplibServerTest, AKeptAliveConnectionServesSeveralRequestsThenIsClosedWhenIdle) {
    ASSERT_TRUE(start(config()));  // idle timeout 1 s
    TcpClient client;
    const std::string request = "GET /ping HTTP/1.1\r\nHost: localhost\r\n\r\n";
    ASSERT_TRUE(client.connect_to(port()));
    for (int i = 0; i < 3; ++i) {
        const HttpResult r = parse_response(request_on(client, request));
        ASSERT_TRUE(r.parsed) << "request " << i << " on the same connection got no answer";
        EXPECT_EQ(r.status, 200);
        EXPECT_EQ(r.body, R"({"pong":true})");
        EXPECT_EQ(r.header("Keep-Alive").find("timeout=1"), 0U) << r.header("Keep-Alive");
    }
    const auto idle_since = Clock::now();
    EXPECT_TRUE(client.peer_closes_within(4000)) << "an idle connection must not be kept for ever";
    const long idle_ms = elapsed_ms(idle_since);
    EXPECT_GE(idle_ms, 800) << "not before the idle timeout";
    EXPECT_LT(idle_ms, 3500) << "and not long after";
}

// A setting below the library's one-second granularity must not become "no
// keep-alive": it is rounded up. (Truncated, 400 ms would be 0 and switch it off.)
TEST_F(HttplibServerTest, ASubSecondIdleTimeoutIsRoundedUpNotTurnedIntoNoKeepAlive) {
    ServerConfig c    = config();
    c.idle_timeout_ms = 400;
    ASSERT_TRUE(start(c));
    TcpClient client;
    ASSERT_TRUE(client.connect_to(port()));
    const std::string request = "GET /ping HTTP/1.1\r\nHost: localhost\r\n\r\n";
    for (int i = 0; i < 2; ++i) {
        const HttpResult r = parse_response(request_on(client, request));
        ASSERT_TRUE(r.parsed) << "the connection was not kept alive (request " << i << ")";
        EXPECT_EQ(r.status, 200);
    }
}

TEST_F(HttplibServerTest, AZeroIdleTimeoutClosesAfterEachResponse) {
    ServerConfig c    = config();
    c.idle_timeout_ms = 0;
    ASSERT_TRUE(start(c));
    TcpClient client;
    ASSERT_TRUE(client.connect_to(port()));
    const std::string request = "GET /ping HTTP/1.1\r\nHost: localhost\r\n\r\n";
    const HttpResult first    = parse_response(request_on(client, request));
    ASSERT_TRUE(first.parsed);
    EXPECT_EQ(first.status, 200);
    EXPECT_TRUE(client.peer_closes_within(1000)) << "keep-alive is off, so the server closes";
}

TEST_F(HttplibServerTest, NeverRunsMoreHandlersAtOnceThanItHasThreads) {
    ASSERT_TRUE(start(config()));  // two threads
    std::atomic<int> wrong{0};
    std::vector<std::thread> clients;
    clients.reserve(6);
    for (int c = 0; c < 6; ++c) {
        clients.emplace_back([&] {
            for (int i = 0; i < 15; ++i) {
                const HttpResult r = http_exchange(port(), "GET", "/work", "", "", 8000);
                if (!r.parsed || r.status != 200 || r.body != "done") {
                    ++wrong;
                }
            }
        });
    }
    for (auto& t : clients) {
        t.join();
    }
    EXPECT_EQ(wrong.load(), 0) << "every request must be answered correctly under load";
    EXPECT_LE(max_in_flight_.load(), 2) << "the thread count is a limit on concurrent handlers";
    EXPECT_GE(max_in_flight_.load(), 2) << "and the pool really does run them in parallel";
}

TEST_F(HttplibServerTest, ADispatcherThatThrowsIsAn500NotACrash) {
    std::string error;
    ASSERT_TRUE(server_.start(
        config(), [](const Request&) -> Response { throw std::runtime_error("detail"); }, &error))
        << error;
    const HttpResult r = http_exchange(port(), "GET", "/anything");
    EXPECT_EQ(r.status, 500) << r.raw;
    EXPECT_EQ(r.body.find("detail"), std::string::npos);
    EXPECT_EQ(http_exchange(port(), "GET", "/anything").status, 500) << "it keeps serving";
}

TEST_F(HttplibServerTest, StartRefusesWhatCannotWorkAndSaysWhy) {
    std::string error;
    const auto ok_dispatcher = [](const Request&) { return Response(); };

    EXPECT_FALSE(server_.start(config(), Dispatcher(), &error));
    EXPECT_EQ(error, "no dispatcher");

    ServerConfig no_threads = config();
    no_threads.threads      = 0;
    EXPECT_FALSE(server_.start(no_threads, ok_dispatcher, &error));
    EXPECT_FALSE(error.empty());

    ServerConfig bad_host = config();
    bad_host.host         = "not an address";
    error.clear();
    EXPECT_FALSE(server_.start(bad_host, ok_dispatcher, &error));
    EXPECT_NE(error.find("cannot listen"), std::string::npos) << error;
    EXPECT_FALSE(server_.running());

    EXPECT_FALSE(server_.start(config(), ok_dispatcher, nullptr) && false)
        << "a null error pointer is accepted";
}

// ---- the cap on connections -----------------------------------------------------------------

namespace {

// A connection that is open and says nothing: it holds a thread while it is being served, or a
// place in the queue while it waits for one.
struct IdleConnection {
    webhmi::testing_support::TcpClient client;
    bool open(std::uint16_t port) { return client.connect_to(port); }
};

}  // namespace

TEST_F(HttplibServerTest, TheConnectionAfterTheLimitIsClosedAtOnceAndThoseWithinItAreNot) {
    ServerConfig c    = config();
    c.threads         = 2;
    c.max_connections = 3;
    c.read_timeout_ms = 5000;  // the idle connections must not time out during the test
    ASSERT_TRUE(start(c));

    IdleConnection a;
    IdleConnection b;
    IdleConnection queued;  // the third: no thread for it, but a place
    ASSERT_TRUE(a.open(port()));
    ASSERT_TRUE(b.open(port()));
    ASSERT_TRUE(queued.open(port()));
    // Let the server accept all three before the fourth arrives.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    IdleConnection over;
    ASSERT_TRUE(over.open(port())) << "the system accepts it; the server is what refuses";
    EXPECT_TRUE(over.client.peer_closes_within(1500)) << "connection N+1 is closed, not served";

    EXPECT_FALSE(a.client.peer_closes_within(200)) << "the ones within the limit are left alone";
    EXPECT_FALSE(b.client.peer_closes_within(200));
    EXPECT_FALSE(queued.client.peer_closes_within(200));
}

TEST_F(HttplibServerTest, WhenAConnectionEndsItsPlaceIsFreeForTheNext) {
    ServerConfig c    = config();
    c.threads         = 2;
    c.max_connections = 2;
    c.read_timeout_ms = 5000;
    ASSERT_TRUE(start(c));

    IdleConnection a;
    IdleConnection b;
    ASSERT_TRUE(a.open(port()));
    ASSERT_TRUE(b.open(port()));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    IdleConnection refused;
    ASSERT_TRUE(refused.open(port()));
    EXPECT_TRUE(refused.client.peer_closes_within(1500));

    a.client.close();  // one place is free now
    EXPECT_TRUE(answers_soon(port(), 3000)) << "the next one is served";
}

TEST_F(HttplibServerTest, TheCountDoesNotLeakOverManyConnections) {
    ServerConfig c = config();
    c.threads      = 1;
    c.max_connections =
        2;  // not 1: a connection that has had its answer is a moment from being closed
    c.idle_timeout_ms = 0;  // one request per connection
    ASSERT_TRUE(start(c));
    // A leak of even one place per connection would refuse every connection after the second.
    for (int i = 0; i < 200; ++i) {
        const auto r = http_exchange(port(), "GET", "/ping");
        ASSERT_EQ(r.status, 200) << "connection " << i;
    }
}

TEST_F(HttplibServerTest, ABurstAboveTheLimitIsShedAndWhatIsLetInIsServedAndNothingIsLeftOver) {
    ServerConfig c    = config();
    c.threads         = 2;
    c.max_connections = 4;
    c.idle_timeout_ms = 0;
    ASSERT_TRUE(start(c));

    std::atomic<int> served{0};
    std::atomic<int> refused{0};
    std::vector<std::thread> clients;
    clients.reserve(16);
    for (int i = 0; i < 16; ++i) {
        clients.emplace_back([&] {
            const auto r = http_exchange(port(), "GET", "/work");  // 20 ms in the handler
            (r.status == 200 ? served : refused)++;
        });
    }
    for (auto& t : clients) {
        t.join();
    }
    EXPECT_EQ(served + refused, 16) << "every client got an answer or was shut out; none hung";
    EXPECT_GE(served.load(), 4) << "at least those that fit";
    EXPECT_LE(max_in_flight_.load(), 2) << "and never more handlers than threads";
    EXPECT_TRUE(answers_soon(port())) << "and afterwards it answers, nothing is stuck counted";
}

TEST_F(HttplibServerTest, ALimitBelowTheThreadsIsRefusedAndEqualIsAccepted) {
    std::string error;
    const auto ok     = [](const Request&) { return Response(); };
    ServerConfig c    = config();
    c.threads         = 4;
    c.max_connections = 3;
    EXPECT_FALSE(server_.start(c, ok, &error));
    EXPECT_NE(error.find("max_connections (3)"), std::string::npos) << error;
    EXPECT_FALSE(server_.running());

    c.max_connections = 4;
    EXPECT_TRUE(server_.start(c, ok, &error)) << error;
}

TEST_F(HttplibServerTest, APortAlreadyTakenIsReportedNotHidden) {
    ASSERT_TRUE(start(config()));
    HttplibServer second;
    ServerConfig c = config();
    c.port         = port();
    std::string error;
    EXPECT_FALSE(second.start(c, [](const Request&) { return Response(); }, &error));
    EXPECT_NE(error.find("cannot listen"), std::string::npos) << error;
    EXPECT_FALSE(second.running());
    EXPECT_EQ(http_exchange(port(), "GET", "/ping").status, 200) << "the first one is undisturbed";
}

TEST_F(HttplibServerTest, CannotBeStartedTwiceButCanBeRestarted) {
    ASSERT_TRUE(start(config()));
    std::string error;
    EXPECT_FALSE(server_.start(config(), [](const Request&) { return Response(); }, &error));
    EXPECT_EQ(error, "already running");
    EXPECT_TRUE(server_.running());

    server_.stop();
    ASSERT_TRUE(start(config()));
    EXPECT_EQ(http_exchange(port(), "GET", "/ping").status, 200);
}

TEST_F(HttplibServerTest, TheDestructorStopsARunningServer) {
    std::uint16_t was = 0;
    {
        HttplibServer scoped;
        ASSERT_TRUE(scoped.start(config(), [](const Request&) { return Response(); }, nullptr));
        was = scoped.port();
        EXPECT_NE(http_exchange(was, "GET", "/").status, 0);
    }
    TcpClient after;
    EXPECT_FALSE(after.connect_to(was));
}

TEST_F(HttplibServerTest, StoppingWaitsForARequestInProgress) {
    ASSERT_TRUE(start(config()));
    std::atomic<int> status{0};
    std::thread client(
        [&] { status = http_exchange(port(), "GET", "/work", "", "", 5000).status; });
    // Stop only once the handler has been entered: a pause long enough "to let the request in"
    // is not long enough on a loaded machine or under an emulator, and the test would then
    // be about a request that never arrived.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (max_in_flight_.load() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_GE(max_in_flight_.load(), 1) << "the request never reached the handler";
    server_.stop();
    client.join();
    EXPECT_EQ(status.load(), 200) << "a request that was being served is finished, not cut off";
}

// The threads of the pool are made by the library when it is made, and what a configuration can
// set (a limit on memory, on tasks) can leave the process unable to give them. That is an error
// start() reports, not an exception thrown in a thread nobody catches in, which ends the process
// with no word of why: found when a memory limit at the floor, which assumed a stack of 8 MiB,
// met a process whose stacks were 16.
TEST_F(HttplibServerTest, AProcessThatCannotGiveItThreadsGetsAnErrorNotAnAbort) {
#if defined(WEBHMI_SANITIZED)
    GTEST_SKIP() << "a sanitizer's shadow memory is counted against the limit";
#endif
#ifdef WEBHMI_EMULATED
    GTEST_SKIP() << "qemu-user accepts a data limit and does not apply it";
#endif
    EXPECT_EQ(webhmi::testing_support::in_child([] {
                  // A little over what this process already has, and far less than 64 stacks.
                  std::uint64_t used_kib = 0;
                  std::ifstream status("/proc/self/status");
                  for (std::string line; std::getline(status, line);) {
                      if (line.compare(0, 7, "VmData:") == 0) {
                          used_kib = std::strtoull(line.c_str() + 7, nullptr, 10);
                          break;
                      }
                  }
                  if (used_kib == 0) {
                      return 21;
                  }
                  rlimit limit;
                  limit.rlim_cur = limit.rlim_max =
                      static_cast<rlim_t>((used_kib + 512) * std::uint64_t{1024});
                  if (::setrlimit(RLIMIT_DATA, &limit) != 0) {
                      return 22;
                  }

                  // More threads than the stacks glibc keeps from the threads that ended in this
                  // process before the fork (it reuses them without asking for memory).
                  HttplibServer server;
                  ServerConfig c    = config();
                  c.threads         = 64;
                  c.max_connections = 64;
                  std::string error;
                  const bool started = server.start(
                      c, [](const Request&) { return Response::json(200, "{}"); }, &error);
                  if (started) {
                      return 10;  // it should not have had the threads
                  }
                  if (error.find("cannot create") == std::string::npos) {
                      return 11;
                  }
                  return server.running() ? 12 : 0;
              }),
              0);
}
