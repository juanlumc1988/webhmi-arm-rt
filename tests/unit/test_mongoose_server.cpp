// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What is particular to the Mongoose adapter (E5.3), beyond the contract that every adapter meets
// (test_http_server_contract.cpp): the differences that docs/adr/0005 lists, each as a test, so
// that the list says what the code does.

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "tcp_client.h"
#include "webhmi/http/mongoose_server.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"

using namespace std::chrono_literals;
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::TcpClient;
namespace http = webhmi::http;

namespace {

class MongooseServerTest : public ::testing::Test {
protected:
    static http::ServerConfig config() {
        http::ServerConfig c;
        c.port             = 0;
        c.threads          = 4;
        c.max_connections  = 16;
        c.read_timeout_ms  = 500;
        c.write_timeout_ms = 500;
        c.idle_timeout_ms  = 1000;
        c.max_body_bytes   = 1000;
        return c;
    }
    bool start(const http::ServerConfig& c) {
        std::string error;
        const bool ok = server_.start(
            c,
            [this](const http::Request& r) -> http::Response {
                if (r.path == "/slow") {
                    const int now = ++in_flight_;
                    int max       = max_in_flight_.load();
                    while (now > max && !max_in_flight_.compare_exchange_weak(max, now)) {
                    }
                    std::this_thread::sleep_for(100ms);
                    --in_flight_;
                    return http::Response::json(200, "{}");
                }
                if (r.path == "/header") {
                    http::Response out;
                    out.set_header("X-Sneaky", "value\r\nSet-Cookie: stolen=1");
                    out.body = "x";
                    return out;
                }
                http::Response out;
                out.body = "path=" + std::to_string(r.path.size());
                return out;
            },
            &error);
        EXPECT_TRUE(ok) << error;
        return ok;
    }
    void TearDown() override { server_.stop(); }

    http::MongooseServer server_;
    std::atomic<int> in_flight_{0};
    std::atomic<int> max_in_flight_{0};
};

}  // namespace

TEST_F(MongooseServerTest, ServesOneRequestAtATimeWhateverThreadsWereAsked) {
    ASSERT_TRUE(start(config()));  // four asked
    std::vector<std::thread> clients;
    clients.reserve(6);
    for (int i = 0; i < 6; ++i) {
        clients.emplace_back(
            [this] { http_exchange(server_.port(), "GET", "/slow", "", "", 5000); });
    }
    for (std::thread& t : clients) {
        t.join();
    }
    EXPECT_EQ(max_in_flight_.load(), 1)
        << "one loop, one request at a time: which is never more than the threads asked for";
}

TEST_F(MongooseServerTest, ARequestThatDeclaresAnOversizeBodyIsRefusedBeforeTheBodyIsSent) {
    ASSERT_TRUE(start(config()));
    TcpClient client;
    ASSERT_TRUE(client.connect_to(server_.port()));
    ASSERT_TRUE(client.send_all(
        "POST /x HTTP/1.1\r\nHost: localhost\r\nContent-Length: 100000000\r\n\r\n"));
    // No body follows, and the answer does not wait for one.
    const std::string raw = client.read_until_close(1000);
    EXPECT_NE(raw.find("413"), std::string::npos) << raw;
}

// Mongoose's parser gives up on a Content-Length that is not a number, and closes the connection
// without an answer; the request never reaches the application.
TEST_F(MongooseServerTest, ALengthThatIsNotANumberClosesTheConnectionWithoutAnAnswer) {
    ASSERT_TRUE(start(config()));
    for (const char* length : {"ten", "-5", "12abc"}) {
        TcpClient client;
        ASSERT_TRUE(client.connect_to(server_.port())) << length;
        ASSERT_TRUE(
            client.send_all(std::string("POST /x HTTP/1.1\r\nHost: localhost\r\nContent-Length: ") +
                            length + "\r\n\r\nabc"));
        bool closed           = false;
        const std::string raw = client.read_until_close(1500, &closed);
        EXPECT_TRUE(closed) << length;
        EXPECT_EQ(raw.find("200"), std::string::npos) << length << ": " << raw;
    }
    EXPECT_EQ(http_exchange(server_.port(), "GET", "/x").status, 200) << "and the server is fine";
}

TEST_F(MongooseServerTest, AChunkedRequestIsRefusedWith411) {
    ASSERT_TRUE(start(config()));
    TcpClient client;
    ASSERT_TRUE(client.connect_to(server_.port()));
    ASSERT_TRUE(
        client.send_all("POST /x HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n"
                        "3\r\nabc\r\n0\r\n\r\n"));
    const std::string raw = client.read_until_close(1000);
    EXPECT_NE(raw.find("411"), std::string::npos) << raw;
    EXPECT_NE(raw.find("length_required"), std::string::npos) << "with the error shape of the API";
}

TEST_F(MongooseServerTest, AHeadThatNeverEndsIsRefusedWith431) {
    ASSERT_TRUE(start(config()));
    TcpClient client;
    ASSERT_TRUE(client.connect_to(server_.port()));
    std::string head = "GET /x HTTP/1.1\r\nHost: localhost\r\n";
    for (int i = 0; i < 40; ++i) {
        head += "X-Filler-" + std::to_string(i) + ": " + std::string(500, 'f') + "\r\n";
    }
    ASSERT_TRUE(client.send_all(head));  // 20 KB and no blank line
    const std::string raw = client.read_until_close(1000);
    EXPECT_NE(raw.find("431"), std::string::npos) << raw.substr(0, 200);
}

TEST_F(MongooseServerTest, APathIsNotLimitedInLengthAsItIsInTheOtherAdapter) {
    ASSERT_TRUE(start(config()));
    const auto answer = http_exchange(server_.port(), "GET", "/" + std::string(2000, 'p'));
    EXPECT_EQ(answer.status, 200);
    EXPECT_EQ(answer.body, "path=2001");
}

TEST_F(MongooseServerTest, AHeaderOfTheApplicationCannotSplitTheAnswer) {
    ASSERT_TRUE(start(config()));
    const auto answer = http_exchange(server_.port(), "GET", "/header");
    EXPECT_EQ(answer.status, 200);
    EXPECT_EQ(answer.header("Set-Cookie"), "<absent>")
        << "the line end was dropped: " << answer.raw;
    EXPECT_NE(answer.header("X-Sneaky"), "<absent>");
}

TEST_F(MongooseServerTest, AHeadRequestGetsTheHeadersAndTheLengthOfTheBodyWithoutIt) {
    ASSERT_TRUE(start(config()));
    const auto answer = http_exchange(server_.port(), "HEAD", "/x");
    EXPECT_EQ(answer.status, 200);
    EXPECT_NE(answer.header("Content-Length"), "0");
    EXPECT_TRUE(answer.body.empty());
}
