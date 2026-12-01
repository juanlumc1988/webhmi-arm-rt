// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/router.h"

#include <atomic>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "http_test_util.h"

#include "webhmi/http/types.h"

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::header_of;

namespace {

Request get(const std::string& path) {
    Request r;
    r.method = Method::kGet;
    r.path   = path;
    return r;
}

Request with_method(Method m, const std::string& path) {
    Request r = get(path);
    r.method  = m;
    return r;
}

Handler text(const std::string& body) {
    return [body](const Request&) {
        Response r;
        r.body = body;
        return r;
    };
}

}  // namespace

TEST(RouterAdd, AcceptsWellFormedPatterns) {
    Router r;
    EXPECT_TRUE(r.add(Method::kGet, "/", text("root")));
    EXPECT_TRUE(r.add(Method::kGet, "/api/v1/health", text("h")));
    EXPECT_TRUE(r.add(Method::kGet, "/items/{id}", text("i")));
    EXPECT_TRUE(r.add(Method::kGet, "/items/{id}/history/{n}", text("n")));
    EXPECT_TRUE(r.add(Method::kPost, "/items/{id}", text("post"))) << "same pattern, other method";
}

TEST(RouterAdd, RefusesMalformedPatternsAndDuplicatesAndEmptyHandlers) {
    Router r;
    ASSERT_TRUE(r.add(Method::kGet, "/a", text("a")));
    const char* bad[] = {"",           "a",          "a/b",      "/a/{",      "/a/}",
                         "/a/{}",      "/a/{x",      "/a/x}",    "/a/{x}{y}", "/a/pre{x}",
                         "/a/{x}post", "/a/{x}/{x}", "/a/{{x}}", "/a//b",     "/a/"};
    for (const char* p : bad) {
        EXPECT_FALSE(r.add(Method::kGet, p, text("x"))) << "'" << p << "'";
    }
    EXPECT_FALSE(r.add(Method::kGet, "/a", text("again"))) << "a duplicate";
    EXPECT_FALSE(r.add(Method::kGet, "/b", Handler())) << "an empty handler";
}

TEST(RouterRoutes, ListsWhatWasRegisteredInOrderAndNothingElse) {
    Router r;
    EXPECT_TRUE(r.routes().empty());
    r.add(Method::kGet, "/b", text("b"));
    r.add(Method::kPost, "/a/{id}", text("a"));
    r.add(Method::kGet, "/a/{id}", text("a"));
    EXPECT_FALSE(r.add(Method::kGet, "/a/{id}", text("again"))) << "a refused route is not listed";
    EXPECT_FALSE(r.add(Method::kGet, "/bad{", text("bad")));

    const auto routes = r.routes();
    ASSERT_EQ(routes.size(), 3U);
    EXPECT_EQ(routes[0].first, Method::kGet);
    EXPECT_EQ(routes[0].second, "/b");
    EXPECT_EQ(routes[1].first, Method::kPost);
    EXPECT_EQ(routes[1].second, "/a/{id}");
    EXPECT_EQ(routes[2].first, Method::kGet);
    EXPECT_EQ(routes[2].second, "/a/{id}");
}

TEST(RouterDispatch, RunsTheRegisteredHandler) {
    Router r;
    r.add(Method::kGet, "/api/v1/health", text("alive"));
    const Response resp = r.dispatch(get("/api/v1/health"));
    EXPECT_EQ(resp.status, 200);
    EXPECT_EQ(resp.body, "alive");
}

TEST(RouterDispatch, ExposesPathParametersDecoded) {
    Router r;
    r.add(Method::kGet, "/items/{id}/history/{n}", [](const Request& req) {
        Response resp;
        resp.body = req.params.at("id") + "|" + req.params.at("n");
        return resp;
    });
    EXPECT_EQ(r.dispatch(get("/items/42/history/7")).body, "42|7");
    EXPECT_EQ(r.dispatch(get("/items/a%20b/history/x%2Fy")).body, "a b|x/y")
        << "an encoded slash is part of the parameter, not a separator";
}

TEST(RouterDispatch, ParametersNeverMatchAnEmptySegment) {
    Router r;
    r.add(Method::kGet, "/items/{id}", text("item"));
    EXPECT_EQ(r.dispatch(get("/items/")).status, 404);
    EXPECT_EQ(r.dispatch(get("/items")).status, 404);
    EXPECT_EQ(r.dispatch(get("/items//")).status, 404);
}

TEST(RouterDispatch, ALiteralSegmentBeatsAParameterWhateverTheOrder) {
    for (const bool literal_first : {true, false}) {
        Router r;
        if (literal_first) {
            r.add(Method::kGet, "/items/new", text("literal"));
            r.add(Method::kGet, "/items/{id}", text("param"));
        } else {
            r.add(Method::kGet, "/items/{id}", text("param"));
            r.add(Method::kGet, "/items/new", text("literal"));
        }
        EXPECT_EQ(r.dispatch(get("/items/new")).body, "literal") << literal_first;
        EXPECT_EQ(r.dispatch(get("/items/other")).body, "param") << literal_first;
    }
}

TEST(RouterDispatch, TheRootIsARoute) {
    Router r;
    r.add(Method::kGet, "/", text("root"));
    EXPECT_EQ(r.dispatch(get("/")).body, "root");
    EXPECT_EQ(r.dispatch(get("/x")).status, 404);
}

TEST(RouterDispatch, AnUnknownPathIs404WithTheStandardJsonError) {
    Router r;
    r.add(Method::kGet, "/known", text("k"));
    const Response resp = r.dispatch(get("/unknown"));
    EXPECT_EQ(resp.status, 404);
    EXPECT_EQ(resp.body, R"({"error":{"code":"not_found","message":"no such resource"}})");
    EXPECT_EQ(header_of(resp, "Content-Type"), "application/json");
}

TEST(RouterDispatch, PathsThatDifferInSlashesOrCaseAreDifferentPaths) {
    Router r;
    r.add(Method::kGet, "/api/v1/health", text("h"));
    for (const char* p :
         {"/api/v1/health/", "//api/v1/health", "/api//v1/health", "/API/v1/health"}) {
        EXPECT_EQ(r.dispatch(get(p)).status, 404) << p;
    }
}

TEST(RouterDispatch, AWrongMethodIs405WithAnAllowHeader) {
    Router r;
    r.add(Method::kGet, "/thing", text("g"));
    r.add(Method::kPut, "/thing", text("p"));
    r.add(Method::kDelete, "/thing", text("d"));

    const Response resp = r.dispatch(with_method(Method::kPost, "/thing"));
    EXPECT_EQ(resp.status, 405);
    ASSERT_TRUE(resp.header("Allow").has_value());
    EXPECT_EQ(header_of(resp, "Allow"), "GET, HEAD, PUT, DELETE") << "HEAD comes with GET";
    EXPECT_NE(resp.body.find("method_not_allowed"), std::string::npos);
}

TEST(RouterDispatch, TheMethodDecidesWhichHandlerRunsOnTheSamePath) {
    Router r;
    r.add(Method::kGet, "/thing", text("read"));
    r.add(Method::kPost, "/thing", text("write"));
    EXPECT_EQ(r.dispatch(with_method(Method::kGet, "/thing")).body, "read");
    EXPECT_EQ(r.dispatch(with_method(Method::kPost, "/thing")).body, "write");
}

TEST(RouterDispatch, HeadIsAnsweredFromGetWithTheLengthButNoBody) {
    Router r;
    r.add(Method::kGet, "/doc", [](const Request&) {
        Response resp = Response::json(200, R"({"a":"twelve chars"})");
        resp.set_header("X-Custom", "yes");
        return resp;
    });
    const Response resp = r.dispatch(with_method(Method::kHead, "/doc"));
    EXPECT_EQ(resp.status, 200);
    EXPECT_TRUE(resp.body.empty());
    EXPECT_EQ(header_of(resp, "Content-Length"), "20");
    EXPECT_EQ(header_of(resp, "X-Custom"), "yes");
    EXPECT_EQ(header_of(resp, "Content-Type"), "application/json");
}

TEST(RouterDispatch, HeadOnAnUnknownPathOrWithoutAGetRouteIsTheSameErrorAsAnyMethod) {
    Router r;
    r.add(Method::kPost, "/only-post", text("p"));
    EXPECT_EQ(r.dispatch(with_method(Method::kHead, "/nowhere")).status, 404);
    const Response resp = r.dispatch(with_method(Method::kHead, "/only-post"));
    EXPECT_EQ(resp.status, 405);
    EXPECT_EQ(header_of(resp, "Allow"), "POST");
}

TEST(RouterDispatch, ABadPathIs400BeforeAnyRouteIsConsidered) {
    Router r;
    r.add(Method::kGet, "/{x}", text("catch-all one segment"));
    for (const char* p : {"", "no-slash", "/a%zz", "/a%", "/%00", "/ok/%1"}) {
        const Response resp = r.dispatch(get(p));
        EXPECT_EQ(resp.status, 400) << "'" << p << "'";
        EXPECT_NE(resp.body.find("bad_request"), std::string::npos);
    }
}

TEST(RouterDispatch, AThrowingHandlerIs500WithoutLeakingItsMessage) {
    Router r;
    r.add(Method::kGet, "/boom", [](const Request&) -> Response {
        throw std::runtime_error("secret detail: /etc/shadow");
    });
    r.add(Method::kGet, "/weird", [](const Request&) -> Response { throw 42; });

    for (const char* p : {"/boom", "/weird"}) {
        const Response resp = r.dispatch(get(p));
        EXPECT_EQ(resp.status, 500) << p;
        EXPECT_EQ(resp.body.find("secret"), std::string::npos)
            << "the exception text must not reach the client";
        EXPECT_NE(resp.body.find("internal_error"), std::string::npos);
    }
}

TEST(RouterDispatch, DoesNotModifyTheRequestTheCallerKeeps) {
    Router r;
    r.add(Method::kGet, "/items/{id}", text("x"));
    const Request req = get("/items/9");
    r.dispatch(req);
    EXPECT_TRUE(req.params.empty()) << "the router works on its own copy";
}

TEST(RouterFallback, AnswersWhereNoRouteHasThePathForEveryMethod) {
    Router r;
    r.add(Method::kGet, "/api/x", text("route"));
    r.set_fallback([](const Request& req) {
        Response resp;
        resp.body = std::string("fallback ") + to_string(req.method) + " " + req.path;
        return resp;
    });
    EXPECT_EQ(r.dispatch(get("/other")).body, "fallback GET /other");
    EXPECT_EQ(r.dispatch(with_method(Method::kPost, "/other")).body, "fallback POST /other");
    EXPECT_EQ(r.dispatch(with_method(Method::kHead, "/other")).body, "fallback HEAD /other")
        << "HEAD is the fallback's to answer";
    EXPECT_EQ(r.dispatch(get("/")).body, "fallback GET /");
}

TEST(RouterFallback, NeverReplacesARoute) {
    Router r;
    r.add(Method::kGet, "/api/x", text("route"));
    r.set_fallback(text("fallback"));
    EXPECT_EQ(r.dispatch(get("/api/x")).body, "route");
    const Response wrong = r.dispatch(with_method(Method::kPost, "/api/x"));
    EXPECT_EQ(wrong.status, 405) << "the path has a route: not a file lookup";
    EXPECT_EQ(header_of(wrong, "Allow"), "GET, HEAD");
}

TEST(RouterFallback, DoesNotSeeABadPathAndHasNoParams) {
    Router r;
    bool called = false;
    r.set_fallback([&called](const Request& req) {
        called = true;
        EXPECT_TRUE(req.params.empty());
        return Response();
    });
    EXPECT_EQ(r.dispatch(get("/a%zz")).status, 400);
    EXPECT_EQ(r.dispatch(get("no-slash")).status, 400);
    EXPECT_FALSE(called);
    r.dispatch(get("/fine"));
    EXPECT_TRUE(called);
}

TEST(RouterFallback, AThrowingFallbackIs500WithoutLeakingAndAnEmptyOneRemovesIt) {
    Router r;
    r.set_fallback([](const Request&) -> Response { throw std::runtime_error("secret"); });
    const Response resp = r.dispatch(get("/x"));
    EXPECT_EQ(resp.status, 500);
    EXPECT_EQ(resp.body.find("secret"), std::string::npos);

    r.set_fallback(Handler());
    EXPECT_EQ(r.dispatch(get("/x")).status, 404) << "back to the router's own 404";
}

TEST(RouterDispatch, ManyThreadsMayDispatchAtOnce) {
    Router r;
    r.add(Method::kGet, "/items/{id}", [](const Request& req) {
        Response resp;
        resp.body = req.params.at("id");
        return resp;
    });
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 20000; ++i) {
                const std::string id = std::to_string(t * 100000 + i);
                if (r.dispatch(get("/items/" + id)).body != id) {
                    ++wrong;
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    EXPECT_EQ(wrong.load(), 0);
}
