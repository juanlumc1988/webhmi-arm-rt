// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The chain every request passes through, and the three steps it carries: who
// may ask, how much may be asked, what is kept a record of.

#include "webhmi/http/middleware.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "http_test_util.h"
#include "tcp_client.h"
#include "webhmi/http/audit.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/httplib_server.h"
#include "webhmi/http/limits.h"
#include "webhmi/http/router.h"
#include "webhmi/http/server.h"
#include "webhmi/http/types.h"
#include "webhmi/security/role.h"

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::header_of;
using webhmi::testing_support::http_exchange;

namespace {

Request get(const std::string& path) {
    Request r;
    r.path = path;
    return r;
}

Response text(const std::string& body) {
    Response r;
    r.body = body;
    return r;
}

// A step that notes when it is entered and left, and passes the request on.
Middleware tracing(std::vector<std::string>* log, const std::string& name) {
    return [log, name](const Request& request, const Handler& next) {
        log->push_back(name + ":in");
        Response response = next(request);
        log->push_back(name + ":out");
        return response;
    };
}

}  // namespace

// ---- the chain ----------------------------------------------------------------------

TEST(MiddlewareChain, WithNoStepsItIsTheTerminal) {
    const MiddlewareChain chain;
    const Handler handler = chain.wrap([](const Request& r) { return text("terminal " + r.path); });
    EXPECT_EQ(handler(get("/x")).body, "terminal /x");
}

TEST(MiddlewareChain, StepsRunInTheOrderTheyWereAddedAndReturnInTheReverse) {
    std::vector<std::string> log;
    MiddlewareChain chain;
    chain.use(tracing(&log, "a"));
    chain.use(tracing(&log, "b"));
    chain.use(tracing(&log, "c"));
    const Handler handler = chain.wrap([&log](const Request&) {
        log.emplace_back("terminal");
        return text("done");
    });
    EXPECT_EQ(handler(get("/")).body, "done");
    EXPECT_EQ(log, (std::vector<std::string>{"a:in", "b:in", "c:in", "terminal", "c:out", "b:out",
                                             "a:out"}));
    EXPECT_EQ(chain.size(), 3U);
}

TEST(MiddlewareChain, AStepThatDoesNotCallNextShortCircuitsEverythingAfterIt) {
    std::vector<std::string> log;
    MiddlewareChain chain;
    chain.use(tracing(&log, "outer"));
    chain.use([&log](const Request&, const Handler&) {
        log.emplace_back("refuse");
        return Response::error(403, "forbidden", "no");
    });
    chain.use(tracing(&log, "inner"));
    const Handler handler = chain.wrap([&log](const Request&) {
        log.emplace_back("terminal");
        return text("never");
    });

    const Response r = handler(get("/"));
    EXPECT_EQ(r.status, 403);
    EXPECT_EQ(log, (std::vector<std::string>{"outer:in", "refuse", "outer:out"}))
        << "the outer step still sees the answer; the inner one and the terminal never run";
}

TEST(MiddlewareChain, AStepMayChangeTheRequestOnTheWayInAndTheResponseOnTheWayOut) {
    MiddlewareChain chain;
    chain.use([](const Request& request, const Handler& next) {
        Response r = next(request);
        r.set_header("X-Outer", "saw " + r.body);
        return r;
    });
    chain.use([](const Request& request, const Handler& next) {
        Request changed = request;
        changed.path += "/rewritten";
        changed.headers.emplace_back("X-Added", "yes");
        return next(changed);
    });
    const Handler handler = chain.wrap([](const Request& r) {
        return text(r.path + "|" + std::string(r.header("X-Added").value_or("no")));
    });
    const Response r      = handler(get("/p"));
    EXPECT_EQ(r.body, "/p/rewritten|yes");
    EXPECT_EQ(header_of(r, "X-Outer"), "saw /p/rewritten|yes");
}

TEST(MiddlewareChain, AStepThatThrowsIs500AndTheStepsOutsideItStillSeeIt) {
    std::vector<std::string> log;
    int status_seen_outside = 0;
    MiddlewareChain chain;
    chain.use([&status_seen_outside](const Request& request, const Handler& next) {
        const Response r    = next(request);
        status_seen_outside = r.status;
        return r;
    });
    chain.use([](const Request&, const Handler&) -> Response {
        throw std::runtime_error("secret detail");
    });
    chain.use(tracing(&log, "inner"));
    const Handler handler = chain.wrap([](const Request&) { return text("never"); });

    const Response r = handler(get("/"));
    EXPECT_EQ(r.status, 500);
    EXPECT_EQ(status_seen_outside, 500);
    EXPECT_EQ(r.body.find("secret"), std::string::npos) << "the text of an exception is not sent";
    EXPECT_TRUE(log.empty()) << "a step that fails does not let the request through";
}

TEST(MiddlewareChain, AThrowingTerminalIs500AlsoThroughTheChain) {
    MiddlewareChain chain;
    int status_seen = 0;
    chain.use([&status_seen](const Request& request, const Handler& next) {
        const Response r = next(request);
        status_seen      = r.status;
        return r;
    });
    const Handler handler =
        chain.wrap([](const Request&) -> Response { throw 42; });  // not even a std::exception
    EXPECT_EQ(handler(get("/")).status, 500);
    EXPECT_EQ(status_seen, 500);
}

TEST(MiddlewareChain, AnEmptyStepIsIgnoredAndLaterStepsDoNotChangeAnEarlierWrap) {
    std::vector<std::string> log;
    MiddlewareChain chain;
    chain.use(Middleware());
    EXPECT_EQ(chain.size(), 0U);
    chain.use(tracing(&log, "a"));
    const Handler first = chain.wrap([](const Request&) { return text("t"); });
    chain.use(tracing(&log, "b"));
    const Handler second = chain.wrap([](const Request&) { return text("t"); });

    first(get("/"));
    EXPECT_EQ(log, (std::vector<std::string>{"a:in", "a:out"})) << "one step, as when it was built";
    log.clear();
    second(get("/"));
    EXPECT_EQ(log, (std::vector<std::string>{"a:in", "b:in", "b:out", "a:out"}));
}

TEST(MiddlewareChain, ItOutlivesTheChainObjectItWasBuiltFrom) {
    Handler handler;
    {
        MiddlewareChain chain;
        chain.use([](const Request& request, const Handler& next) {
            Response r = next(request);
            r.set_header("X-Seen", "yes");
            return r;
        });
        handler = chain.wrap([](const Request&) { return text("ok"); });
    }
    EXPECT_EQ(header_of(handler(get("/")), "X-Seen"), "yes");
}

TEST(MiddlewareChain, ManyThreadsMayPassThroughAtOnce) {
    std::atomic<int> entered{0};
    MiddlewareChain chain;
    chain.use([&entered](const Request& request, const Handler& next) {
        ++entered;
        return next(request);
    });
    chain.use(limit_requests(LimitsConfig()));
    const Handler handler = chain.wrap([](const Request& r) { return text(r.path); });

    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 10000; ++i) {
                const std::string path = "/t" + std::to_string(t) + "/" + std::to_string(i);
                if (handler(get(path)).body != path) {
                    ++wrong;
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    EXPECT_EQ(wrong.load(), 0);
    EXPECT_EQ(entered.load(), 40000);
}

// ---- authentication -----------------------------------------------------------------

namespace {

class ScriptedAuthenticator final : public IAuthenticator {
public:
    explicit ScriptedAuthenticator(AuthResult result) : result_(std::move(result)) {}
    AuthResult check(const Request& request) override {
        ++calls_;
        last_path_ = request.path;
        if (throws_) {
            throw std::runtime_error("authenticator failed");
        }
        return result_;
    }
    void set_throws(bool v) { throws_ = v; }
    int calls() const { return calls_; }
    const std::string& last_path() const { return last_path_; }

private:
    AuthResult result_;
    bool throws_ = false;
    int calls_   = 0;
    std::string last_path_;
};

Handler guarded(IAuthenticator* authenticator, int* terminal_calls) {
    MiddlewareChain chain;
    chain.use(authenticate(authenticator));
    return chain.wrap([terminal_calls](const Request&) {
        ++*terminal_calls;
        return text("secret page");
    });
}

}  // namespace

TEST(Authenticate, AllowAllLetsEverythingThrough) {
    AllowAllAuthenticator allow_all;
    int reached           = 0;
    const Handler handler = guarded(&allow_all, &reached);
    EXPECT_EQ(handler(get("/anything")).body, "secret page");
    EXPECT_EQ(reached, 1);
}

TEST(Authenticate, UnauthorizedIs401WithTheChallengeAndTheRequestDoesNotGoOn) {
    ScriptedAuthenticator denies(AuthResult::unauthorized("Bearer realm=\"webhmi\""));
    int reached           = 0;
    const Handler handler = guarded(&denies, &reached);
    const Response r      = handler(get("/api/v1/status"));
    EXPECT_EQ(r.status, 401);
    EXPECT_EQ(header_of(r, "WWW-Authenticate"), "Bearer realm=\"webhmi\"");
    EXPECT_NE(r.body.find("unauthorized"), std::string::npos);
    EXPECT_EQ(header_of(r, "Content-Type"), "application/json");
    EXPECT_EQ(reached, 0);
    EXPECT_EQ(denies.last_path(), "/api/v1/status") << "the authenticator sees the request";
}

TEST(Authenticate, A401WithoutAChallengeSendsNone) {
    ScriptedAuthenticator denies(AuthResult::unauthorized());
    int reached      = 0;
    const Response r = guarded(&denies, &reached)(get("/"));
    EXPECT_EQ(r.status, 401);
    EXPECT_EQ(header_of(r, "WWW-Authenticate"), "<absent>");
}

TEST(Authenticate, ForbiddenIs403) {
    ScriptedAuthenticator denies(AuthResult::forbidden());
    int reached      = 0;
    const Response r = guarded(&denies, &reached)(get("/"));
    EXPECT_EQ(r.status, 403);
    EXPECT_EQ(reached, 0);
}

TEST(Authenticate, FailsClosedWhenTheAuthenticatorThrows) {
    ScriptedAuthenticator broken(AuthResult::allow());
    broken.set_throws(true);
    int reached      = 0;
    const Response r = guarded(&broken, &reached)(get("/"));
    EXPECT_EQ(r.status, 500);
    EXPECT_EQ(reached, 0) << "an authenticator that cannot decide does not let anyone in";
    EXPECT_EQ(r.body.find("authenticator failed"), std::string::npos);
}

TEST(Authenticate, FailsClosedWithNoAuthenticatorAtAll) {
    int reached      = 0;
    const Response r = guarded(nullptr, &reached)(get("/"));
    EXPECT_EQ(r.status, 500);
    EXPECT_EQ(reached, 0);
}

TEST(Authenticate, EveryRequestIsCheckedNothingIsRemembered) {
    ScriptedAuthenticator allows(AuthResult::allow());
    int reached           = 0;
    const Handler handler = guarded(&allows, &reached);
    for (int i = 0; i < 5; ++i) {
        handler(get("/"));
    }
    EXPECT_EQ(allows.calls(), 5);
}

TEST(MakeAuthenticator, NoneAllowsAndAnythingElseIsAnErrorNotAnOpenDoor) {
    std::string error;
    const std::unique_ptr<IAuthenticator> none =
        make_authenticator("none", webhmi::security::Role::kViewer, &error);
    ASSERT_NE(none, nullptr) << error;
    EXPECT_EQ(none->check(get("/")).outcome, AuthResult::Outcome::kAllow);

    // "password" is the daemon's to build, with its users and its sessions.
    for (const char* mode : {"basic", "token", "None", "NONE", "", " none", "none ", "password"}) {
        error.clear();
        EXPECT_EQ(make_authenticator(mode, webhmi::security::Role::kViewer, &error), nullptr)
            << "'" << mode << "'";
        EXPECT_NE(error.find("not available"), std::string::npos) << error;
    }
    EXPECT_EQ(make_authenticator("token", webhmi::security::Role::kViewer, nullptr), nullptr)
        << "an error text is optional";
}

// ---- limits -------------------------------------------------------------------------

namespace {

Handler limited(const LimitsConfig& config) {
    MiddlewareChain chain;
    chain.use(limit_requests(config));
    return chain.wrap([](const Request&) { return text("ok"); });
}

Request with_headers(std::size_t count, std::size_t value_bytes = 1) {
    Request r = get("/");
    for (std::size_t i = 0; i < count; ++i) {
        r.headers.emplace_back("H" + std::to_string(i), std::string(value_bytes, 'v'));
    }
    return r;
}

}  // namespace

TEST(LimitRequests, ARequestWithinEveryLimitPassesUntouched) {
    EXPECT_EQ(limited(LimitsConfig())(get("/api/v1/status")).body, "ok");
}

TEST(LimitRequests, ThePathLimitIsInclusive) {
    LimitsConfig config;
    config.max_path_chars = 10;
    const Handler handler = limited(config);
    EXPECT_EQ(handler(get("/" + std::string(9, 'a'))).status, 200) << "10 characters";
    const Response r = handler(get("/" + std::string(10, 'a')));
    EXPECT_EQ(r.status, 414) << "11 characters";
    EXPECT_NE(r.body.find("uri_too_long"), std::string::npos);
    EXPECT_EQ(header_of(r, "Content-Type"), "application/json");
}

TEST(LimitRequests, TheHeaderCountLimitIsInclusive) {
    LimitsConfig config;
    config.max_headers    = 3;
    const Handler handler = limited(config);
    EXPECT_EQ(handler(with_headers(3)).status, 200);
    const Response r = handler(with_headers(4));
    EXPECT_EQ(r.status, 431);
    EXPECT_NE(r.body.find("headers_too_large"), std::string::npos);
}

TEST(LimitRequests, TheHeaderSizeCountsNamesAndValuesTogether) {
    LimitsConfig config;
    config.max_header_bytes = 100;
    const Handler handler   = limited(config);

    Request exactly = get("/");
    exactly.headers.emplace_back(std::string(40, 'n'), std::string(60, 'v'));
    EXPECT_EQ(handler(exactly).status, 200) << "40 + 60 = 100";

    Request over = get("/");
    over.headers.emplace_back(std::string(41, 'n'), std::string(60, 'v'));
    EXPECT_EQ(handler(over).status, 431) << "a long name counts as much as a long value";

    Request many = get("/");
    for (int i = 0; i < 11; ++i) {
        many.headers.emplace_back("n", std::string(8, 'v'));  // 9 bytes each, 99 in all
    }
    EXPECT_EQ(handler(many).status, 200);
    many.headers.emplace_back("n", "v");
    EXPECT_EQ(handler(many).status, 431) << "and many small ones add up";
}

TEST(LimitRequests, TheQueryLimitCountsDistinctKeys) {
    LimitsConfig config;
    config.max_query_params = 2;
    const Handler handler   = limited(config);
    Request r               = get("/");
    r.query["a"]            = "1";
    r.query["b"]            = "2";
    EXPECT_EQ(handler(r).status, 200);
    r.query["c"]           = "3";
    const Response refused = handler(r);
    EXPECT_EQ(refused.status, 400);
    EXPECT_NE(refused.body.find("bad_request"), std::string::npos);
}

TEST(LimitRequests, ZeroMeansNoneAllowedNotUnlimited) {
    LimitsConfig config;
    config.max_headers      = 0;
    config.max_query_params = 0;
    const Handler handler   = limited(config);
    EXPECT_EQ(handler(get("/")).status, 200) << "nothing to refuse";
    EXPECT_EQ(handler(with_headers(1)).status, 431);
    Request q    = get("/");
    q.query["a"] = "1";
    EXPECT_EQ(handler(q).status, 400);
}

TEST(LimitRequests, TheNextStepIsNotReachedByARefusedRequest) {
    LimitsConfig config;
    config.max_headers = 1;
    int reached        = 0;
    MiddlewareChain chain;
    chain.use(limit_requests(config));
    const Handler handler = chain.wrap([&reached](const Request&) {
        ++reached;
        return text("ok");
    });
    handler(with_headers(2));
    EXPECT_EQ(reached, 0);
    handler(with_headers(1));
    EXPECT_EQ(reached, 1);
}

// ---- audit --------------------------------------------------------------------------

namespace {

// A clock that moves only when told.
struct FakeClock {
    std::uint64_t now = 1000;
    AuditClock fn() {
        return [this] { return now; };
    }
};

}  // namespace

TEST(AuditRequests, RecordsWhoAskedWhatAndWhatTheyWereTold) {
    RecordingAuditSink sink;
    FakeClock clock;
    MiddlewareChain chain;
    chain.use(audit_requests(&sink, clock.fn()));
    const Handler handler = chain.wrap([&clock](const Request&) {
        clock.now += 250;
        return text("ok");
    });

    Request r          = get("/api/v1/status");
    r.method           = Method::kGet;
    r.remote_address   = "192.0.2.7";
    const Response out = handler(r);
    EXPECT_EQ(out.body, "ok") << "the response is passed on as it is";

    const auto events = sink.events();
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].remote_address, "192.0.2.7");
    EXPECT_EQ(events[0].method, Method::kGet);
    EXPECT_EQ(events[0].path, "/api/v1/status");
    EXPECT_EQ(events[0].status, 200);
    EXPECT_EQ(events[0].duration_us, 250U);
}

TEST(AuditRequests, RecordsTheMethodAndEveryKindOfOutcome) {
    RecordingAuditSink sink;
    Router router;
    router.add(Method::kGet, "/ok", [](const Request&) { return text("ok"); });
    router.add(Method::kGet, "/boom",
               [](const Request&) -> Response { throw std::runtime_error("x"); });
    MiddlewareChain chain;
    chain.use(audit_requests(&sink));
    const Handler handler = chain.wrap([&router](const Request& r) { return router.dispatch(r); });

    handler(get("/ok"));
    handler(get("/missing"));
    handler(get("/boom"));
    Request wrong = get("/ok");
    wrong.method  = Method::kDelete;
    handler(wrong);

    const auto events = sink.events();
    ASSERT_EQ(events.size(), 4U);
    EXPECT_EQ(events[0].status, 200);
    EXPECT_EQ(events[1].status, 404);
    EXPECT_EQ(events[2].status, 500);
    EXPECT_EQ(events[3].status, 405);
    EXPECT_EQ(events[3].method, Method::kDelete);
}

TEST(AuditRequests, TheQueryTheHeadersAndTheBodyAreNeverRecorded) {
    RecordingAuditSink sink;
    MiddlewareChain chain;
    chain.use(audit_requests(&sink));
    const Handler handler = chain.wrap([](const Request&) { return text("ok"); });

    Request r        = get("/login");
    r.method         = Method::kPost;
    r.query["token"] = "SECRET-IN-QUERY";
    r.headers.emplace_back("Authorization", "Bearer SECRET-IN-HEADER");
    r.body = "password=SECRET-IN-BODY";
    handler(r);

    const AuditEvent event       = sink.events().at(0);
    const std::string everything = event.remote_address + event.path;
    EXPECT_EQ(everything.find("SECRET"), std::string::npos);
    EXPECT_EQ(event.path, "/login");
}

TEST(AuditRequests, ALongPathIsRecordedCut) {
    RecordingAuditSink sink;
    MiddlewareChain chain;
    chain.use(audit_requests(&sink));
    const Handler handler = chain.wrap([](const Request&) { return text("ok"); });
    handler(get("/" + std::string(100000, 'a')));
    EXPECT_EQ(sink.events().at(0).path.size(), kMaxAuditPath);
}

TEST(AuditRequests, ASinkThatThrowsDoesNotChangeTheAnswer) {
    class ThrowingSink final : public IAuditSink {
    public:
        void record(const AuditEvent& /*event*/) override { throw std::runtime_error("disk full"); }
    };
    ThrowingSink sink;
    MiddlewareChain chain;
    chain.use(audit_requests(&sink));
    const Handler handler = chain.wrap([](const Request&) { return text("ok"); });
    const Response r      = handler(get("/"));
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, "ok");
}

TEST(AuditRequests, ANullSinkRecordsNothingAndChangesNothing) {
    MiddlewareChain chain;
    chain.use(audit_requests(nullptr));
    const Handler handler = chain.wrap([](const Request&) { return text("ok"); });
    EXPECT_EQ(handler(get("/")).body, "ok");
}

TEST(AuditRequests, AClockThatGoesBackwardsGivesZeroNotAHugeNumber) {
    RecordingAuditSink sink;
    std::uint64_t ticks[] = {5000, 4000};
    int next_tick         = 0;
    MiddlewareChain chain;
    chain.use(audit_requests(&sink, [&] { return ticks[next_tick++ % 2]; }));
    chain.wrap([](const Request&) { return text("ok"); })(get("/"));
    EXPECT_EQ(sink.events().at(0).duration_us, 0U);
}

TEST(AuditRequests, TheRealClockGivesPlausibleDurations) {
    RecordingAuditSink sink;
    MiddlewareChain chain;
    chain.use(audit_requests(&sink));
    chain.wrap([](const Request&) { return text("ok"); })(get("/"));
    EXPECT_LT(sink.events().at(0).duration_us, 5U * 1000U * 1000U);
}

// ---- together: the order that matters ---------------------------------------------

namespace {

// audit -> limits -> auth -> router: the order the daemon uses.
class FullChain : public ::testing::Test {
protected:
    void SetUp() override {
        router_.add(Method::kGet, "/api/ping", [](const Request&) { return text("pong"); });
        LimitsConfig limits;
        limits.max_headers = 4;
        chain_.use(audit_requests(&sink_));
        chain_.use(limit_requests(limits));
        chain_.use(authenticate(&auth_));
        handler_ = chain_.wrap([this](const Request& r) { return router_.dispatch(r); });
    }
    RecordingAuditSink sink_;
    ScriptedAuthenticator auth_{AuthResult::allow()};
    Router router_;
    MiddlewareChain chain_;
    Handler handler_;
};

}  // namespace

TEST_F(FullChain, AnOrdinaryRequestGoesThroughAndIsRecorded) {
    EXPECT_EQ(handler_(get("/api/ping")).body, "pong");
    ASSERT_EQ(sink_.events().size(), 1U);
    EXPECT_EQ(sink_.events()[0].status, 200);
    EXPECT_EQ(auth_.calls(), 1);
}

TEST_F(FullChain, ARequestRefusedByTheLimitsIsRecordedAndNeverReachesAuthentication) {
    const Response r = handler_(with_headers(10));
    EXPECT_EQ(r.status, 431);
    EXPECT_EQ(auth_.calls(), 0) << "cheap checks come before anything that costs";
    ASSERT_EQ(sink_.events().size(), 1U);
    EXPECT_EQ(sink_.events()[0].status, 431) << "what the client was told";
}

TEST_F(FullChain, ARequestRefusedByAuthenticationIsRecordedToo) {
    ScriptedAuthenticator denies(AuthResult::unauthorized());
    MiddlewareChain chain;
    chain.use(audit_requests(&sink_));
    chain.use(authenticate(&denies));
    const Handler handler = chain.wrap([this](const Request& r) { return router_.dispatch(r); });
    EXPECT_EQ(handler(get("/api/ping")).status, 401);
    ASSERT_EQ(sink_.events().size(), 1U);
    EXPECT_EQ(sink_.events()[0].status, 401);
}

TEST_F(FullChain, TheRecordSaysWhoAskedWhenAuthenticationKnows) {
    Identity ana;
    ana.user    = "ana";
    ana.role    = webhmi::security::Role::kOperator;
    ana.session = 42;
    ScriptedAuthenticator knows(AuthResult::allow(ana));
    MiddlewareChain chain;
    chain.use(audit_requests(&sink_));
    chain.use(authenticate(&knows));
    const Handler handler = chain.wrap([this](const Request& r) { return router_.dispatch(r); });
    EXPECT_EQ(handler(get("/api/ping")).status, 200);
    ASSERT_EQ(sink_.events().size(), 1U);
    EXPECT_EQ(sink_.events()[0].user, "ana");
    EXPECT_EQ(sink_.events()[0].session, 42U);
}

TEST_F(FullChain, TheRecordOfARefusalNamesNobody) {
    ScriptedAuthenticator denies(AuthResult::unauthorized());
    MiddlewareChain chain;
    chain.use(audit_requests(&sink_));
    chain.use(authenticate(&denies));
    const Handler handler = chain.wrap([this](const Request& r) { return router_.dispatch(r); });
    EXPECT_EQ(handler(get("/api/ping")).status, 401);
    ASSERT_EQ(sink_.events().size(), 1U);
    EXPECT_EQ(sink_.events()[0].user, "");
    EXPECT_EQ(sink_.events()[0].session, 0U);
}

TEST_F(FullChain, TheRecordOfARefusalOfTheRoleSaysWhoWasRefused) {
    // Someone with a session who asks for what the role does not allow: the answer is a 403 that
    // says nothing about them, and the record says who it was.
    Identity bob;
    bob.user    = "bob";
    bob.role    = webhmi::security::Role::kViewer;
    bob.session = 7;
    ScriptedAuthenticator refuses(AuthResult::forbidden(bob));
    MiddlewareChain chain;
    chain.use(audit_requests(&sink_));
    chain.use(authenticate(&refuses));
    const Handler handler = chain.wrap([this](const Request& r) { return router_.dispatch(r); });
    const Response r      = handler(get("/api/ping"));
    EXPECT_EQ(r.status, 403);
    EXPECT_EQ(r.body.find("bob"), std::string::npos) << "the answer does not name anyone";
    ASSERT_EQ(sink_.events().size(), 1U);
    EXPECT_EQ(sink_.events()[0].status, 403);
    EXPECT_EQ(sink_.events()[0].user, "bob");
    EXPECT_EQ(sink_.events()[0].session, 7U);
}

TEST_F(FullChain, AnAuthenticatorThatFailsIsRecordedAs500) {
    auth_.set_throws(true);
    EXPECT_EQ(handler_(get("/api/ping")).status, 500);
    ASSERT_EQ(sink_.events().size(), 1U);
    EXPECT_EQ(sink_.events()[0].status, 500);
}

// ---- over a real socket --------------------------------------------------------------

TEST_F(FullChain, TheWholeChainOverARealServer) {
    HttplibServer server;
    ServerConfig config;
    config.port = 0;
    std::string error;
    ASSERT_TRUE(server.start(config, handler_, &error)) << error;

    const auto ok = http_exchange(server.port(), "GET", "/api/ping");
    EXPECT_EQ(ok.status, 200);
    EXPECT_EQ(ok.body, "pong");

    std::string many_headers;
    for (int i = 0; i < 8; ++i) {
        many_headers += "X-H" + std::to_string(i) + ": v\r\n";
    }
    const auto too_many = http_exchange(server.port(), "GET", "/api/ping", many_headers);
    EXPECT_EQ(too_many.status, 431);
    EXPECT_NE(too_many.body.find("headers_too_large"), std::string::npos);

    server.stop();
    const auto events = sink_.events();
    ASSERT_EQ(events.size(), 2U);
    EXPECT_EQ(events[0].status, 200);
    EXPECT_EQ(events[0].remote_address, "127.0.0.1");
    EXPECT_EQ(events[1].status, 431);
}
