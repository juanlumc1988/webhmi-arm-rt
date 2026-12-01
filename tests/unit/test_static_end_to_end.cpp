// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The front end over a real socket, next to the API: a directory on disk, the
// site loaded from it, the router with the site as its fallback, and the server.
// What a browser does, as bytes on the wire.

#include <string>

#include <gtest/gtest.h>

#include "tcp_client.h"
#include "temp_tree.h"
#include "webhmi/http/httplib_server.h"
#include "webhmi/http/router.h"
#include "webhmi/http/server.h"
#include "webhmi/http/static_site.h"
#include "webhmi/http/types.h"

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::HttpResult;
using webhmi::testing_support::TempTree;

namespace {

constexpr const char* kSecret = "TOP-SECRET-DO-NOT-SERVE";

class StaticEndToEnd : public ::testing::Test {
protected:
    void SetUp() override {
        std::string binary;
        for (int i = 0; i < 256; ++i) {
            binary.push_back(static_cast<char>(i));
        }
        std::string gzip = "\x1f\x8b";
        gzip.append(6, 'z');
        tree_.write_site("index.html", "<html>hello hmi</html>");
        tree_.write_site("app.js", std::string(300, 'a'));
        tree_.write_site("app.js.gz", gzip);
        tree_.write_site("data.bin", binary);
        TempTree::write(tree_.outside(), "secret.txt", kSecret);
        binary_ = binary;
        gzip_   = gzip;

        std::string error;
        ASSERT_TRUE(site_.load_directory(tree_.site().string(), StaticLimits(), &report_, &error))
            << error;

        ASSERT_TRUE(router_.add(Method::kGet, "/api/v1/health", [](const Request&) {
            return Response::json(200, R"({"status":"ok"})");
        }));
        router_.set_fallback(site_.handler());

        ServerConfig config;
        config.port = 0;
        ASSERT_TRUE(server_.start(
            config, [this](const Request& r) { return router_.dispatch(r); }, &error))
            << error;
    }

    HttpResult exchange(const std::string& method, const std::string& target,
                        const std::string& headers = "") const {
        return http_exchange(server_.port(), method, target, headers);
    }

    TempTree tree_;
    StaticSite site_;
    LoadReport report_;
    Router router_;
    HttplibServer server_;
    std::string binary_;
    std::string gzip_;
};

}  // namespace

TEST_F(StaticEndToEnd, TheBrowserGetsTheFrontEndAtTheRootAndTheApiNextToIt) {
    const HttpResult page = exchange("GET", "/");
    ASSERT_TRUE(page.parsed) << page.raw;
    EXPECT_EQ(page.status, 200);
    EXPECT_EQ(page.body, "<html>hello hmi</html>");
    EXPECT_EQ(page.header("Content-Type"), "text/html; charset=utf-8");
    EXPECT_EQ(page.header("Content-Length"), "22");

    const HttpResult api = exchange("GET", "/api/v1/health");
    EXPECT_EQ(api.status, 200);
    EXPECT_EQ(api.body, R"({"status":"ok"})");

    const HttpResult missing = exchange("GET", "/api/v1/nothing");
    EXPECT_EQ(missing.status, 404);
    EXPECT_NE(missing.body.find("not_found"), std::string::npos);
}

TEST_F(StaticEndToEnd, ARevisitIsAnswered304WithNoBody) {
    const HttpResult first = exchange("GET", "/index.html");
    const std::string etag = first.header("ETag");
    ASSERT_NE(etag, "<absent>");

    const HttpResult again = exchange("GET", "/index.html", "If-None-Match: " + etag + "\r\n");
    ASSERT_TRUE(again.parsed) << again.raw;
    EXPECT_EQ(again.status, 304);
    EXPECT_TRUE(again.body.empty()) << "a 304 carries no body";
    EXPECT_EQ(again.header("ETag"), etag);

    const HttpResult changed = exchange("GET", "/index.html", "If-None-Match: \"old\"\r\n");
    EXPECT_EQ(changed.status, 200);
    EXPECT_EQ(changed.body, "<html>hello hmi</html>");
}

TEST_F(StaticEndToEnd, TheGzipFormTravelsIntactWhenAskedForAndOnlyThen) {
    const HttpResult zipped = exchange("GET", "/app.js", "Accept-Encoding: gzip, deflate\r\n");
    ASSERT_TRUE(zipped.parsed) << zipped.raw;
    EXPECT_EQ(zipped.status, 200);
    EXPECT_EQ(zipped.body, gzip_);
    EXPECT_EQ(zipped.header("Content-Encoding"), "gzip");
    EXPECT_EQ(zipped.header("Vary"), "Accept-Encoding");
    EXPECT_EQ(zipped.header("Content-Length"), std::to_string(gzip_.size()));

    const HttpResult plain = exchange("GET", "/app.js");
    EXPECT_EQ(plain.body, std::string(300, 'a'));
    EXPECT_EQ(plain.header("Content-Encoding"), "<absent>");
    EXPECT_EQ(plain.header("Vary"), "Accept-Encoding");
}

TEST_F(StaticEndToEnd, EveryByteValueSurvivesTheWire) {
    const HttpResult r = exchange("GET", "/data.bin");
    ASSERT_TRUE(r.parsed);
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, binary_);
    EXPECT_EQ(r.header("Content-Type"), "application/octet-stream");
}

TEST_F(StaticEndToEnd, HeadHasTheLengthAndNoBody) {
    const HttpResult r = exchange("HEAD", "/index.html");
    ASSERT_TRUE(r.parsed) << r.raw;
    EXPECT_EQ(r.status, 200);
    EXPECT_TRUE(r.body.empty());
    EXPECT_EQ(r.header("Content-Length"), "22");
    EXPECT_EQ(r.header("Content-Type"), "text/html; charset=utf-8");
}

TEST_F(StaticEndToEnd, WrongMethodsOnAFileAreRefusedAndTheBodyIsDiscarded) {
    const HttpResult r = http_exchange(server_.port(), "POST", "/index.html", "", "payload");
    EXPECT_EQ(r.status, 405);
    EXPECT_EQ(r.header("Allow"), "GET, HEAD");
    EXPECT_EQ(exchange("DELETE", "/app.js").status, 405);
    EXPECT_EQ(exchange("POST", "/nothing").status, 404);
}

TEST_F(StaticEndToEnd, NoRequestOnTheWireReachesAFileOutsideTheRoot) {
    for (const char* target :
         {"/../outside/secret.txt", "/%2e%2e/outside/secret.txt", "/..%2foutside%2fsecret.txt",
          "/index.html/../../outside/secret.txt", "/./../outside/secret.txt",
          "//outside/secret.txt", "/%2e%2e%5coutside%5csecret.txt", "/..\\outside\\secret.txt",
          "/....//outside/secret.txt", "/%252e%252e/outside/secret.txt"}) {
        const HttpResult r = exchange("GET", target);
        EXPECT_EQ(r.raw.find(kSecret), std::string::npos) << target << "\n" << r.raw;
        EXPECT_NE(r.status, 200) << target;
    }
}

TEST_F(StaticEndToEnd, ALongPathIsRefusedBeforeItReachesTheLookup) {
    const HttpResult r = exchange("GET", "/" + std::string(5000, 'a'));
    EXPECT_EQ(r.status, 414);
}
