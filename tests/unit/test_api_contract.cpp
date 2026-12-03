// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The API against its description. docs/api/openapi.json is the contract that a
// client (the front end, a script, a monitor) is written from; these tests hold
// the server to it from both sides:
//
//   - every endpoint the code serves is in the document, and every one in the
//     document is served;
//   - every response the server can give, in every state of the real-time side,
//     is valid against the schema the document gives it, with the headers it says
//     and no others;
//   - the document uses nothing the validator does not understand, so a keyword it
//     would silently ignore cannot creep in.
//
// A contract test that cannot fail is worse than none, so the last group feeds
// the validator responses that are wrong in the ways that matter and requires
// each to be caught.

#include "openapi_validator.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <fstream>
#include <functional>
#include <future>
#include <ios>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "http_test_util.h"
#include "webhmi/api/auth_routes.h"
#include "webhmi/api/bridge_reader.h"
#include "webhmi/api/command_routes.h"
#include "webhmi/api/fake_bridge.h"
#include "webhmi/api/routes.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/auth_password.h"
#include "webhmi/http/cookie.h"
#include "webhmi/http/guard.h"
#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"
#include "webhmi/security/credentials.h"
#include "webhmi/security/login.h"
#include "webhmi/security/password.h"
#include "webhmi/security/session.h"

using namespace webhmi::api;  // NOLINT(google-build-using-namespace)
using webhmi::http::Method;
using webhmi::http::Request;
using webhmi::http::Response;
using webhmi::http::Router;
using webhmi::testing_support::header_of;
using webhmi::testing_support::Json;
using webhmi::testing_support::OpenApiValidator;

namespace {

constexpr std::uint64_t kSecond = 1000000000ULL;

constexpr char kPassword[] = "correct horse battery";

std::string fake_hash() {
    return "pbkdf2-sha256$100000$" + std::string(22, 'A') + "$" + std::string(43, 'A');
}

Json load_spec() {
    const std::string path = std::string(WEBHMI_SOURCE_DIR) + "/docs/api/openapi.json";
    const std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open " + path);
    }
    std::stringstream text;
    text << in.rdbuf();
    return Json::parse(text.str());
}

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

std::string upper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return s;
}

std::string joined(const std::vector<std::string>& lines) {
    std::string out;
    for (const std::string& line : lines) {
        out += "\n  " + line;
    }
    return out;
}

// An RT side that is up and published a status `age_ns` ago.
BridgeSnapshot live(std::uint64_t age_ns) {
    BridgeSnapshot s;
    s.connected                = true;
    s.has_status               = true;
    s.read_at_ns               = 100 * kSecond;
    s.status.timestamp_ns      = s.read_at_ns - age_ns;
    s.status.cycle_count       = 123456;
    s.status.mode              = 2;
    s.status.flags             = 5;
    s.status.worst_lateness_ns = 987654;
    s.status.commands_applied  = 11;
    s.status.commands_rejected = 3;
    s.telemetry.queued         = 7;
    s.telemetry.dropped        = 2;
    s.telemetry.high_water     = 40;
    s.telemetry.capacity       = 1024;
    return s;
}

// One snapshot for each `rt.state`, named by the state it must give.
std::vector<std::pair<std::string, BridgeSnapshot>> every_state() {
    BridgeSnapshot waiting;
    waiting.connected          = true;
    waiting.telemetry.capacity = 1024;
    return {{"disconnected", BridgeSnapshot()},
            {"waiting", waiting},
            {"ok", live(2000000)},
            {"stale", live(5 * kSecond)}};
}

class ThrowingBridge final : public IBridgeReader {
public:
    BridgeSnapshot read() override { throw std::runtime_error("shared memory exploded"); }
    std::size_t drain_telemetry(webhmi::bridge::TelemetryEvent* /*out*/,
                                std::size_t /*max*/) override {
        return 0;
    }
};

struct Operation {
    std::string method;  // upper case, as on the wire
    std::string path;
    Json spec;
};

class ApiContract : public ::testing::Test {
protected:
    void SetUp() override {
        try {
            validator_ = std::make_unique<OpenApiValidator>(load_spec());
        } catch (const std::exception& e) {
            FAIL() << "cannot load docs/api/openapi.json: " << e.what();
        }
        ASSERT_TRUE(register_routes(&router_, &bridge_, ApiConfig()));
        ASSERT_TRUE(
            register_command_routes(&router_, &bridge_, &bridge_, CommandRoutesConfig(), nullptr));

        // The routes of mode `password`, the ones that exist all together, with a verifier that
        // knows one password: how a password is checked is not what is held to the document here.
        webhmi::security::Credentials users;
        std::string why;
        ASSERT_TRUE(webhmi::security::Credentials::parse(
            "ana:" + fake_hash() + ":operator\nbob:" + fake_hash() + ":viewer\n", &users, &why))
            << why;
        webhmi::security::SessionConfig sc;
        sc.max_sessions = 8;
        sessions_       = std::make_unique<webhmi::security::SessionStore>(sc);
        throttle_       = std::make_unique<webhmi::security::LoginThrottle>();
        login_          = std::make_unique<webhmi::security::LoginService>(
            std::move(users), sessions_.get(), throttle_.get(),
            [this](std::string_view password, const webhmi::security::PasswordHash&) {
                if (hold_) {
                    hold_();
                }
                return password == kPassword;
            });
        authenticator_ = std::make_unique<webhmi::http::PasswordAuthenticator>(sessions_.get());
        ASSERT_TRUE(
            register_auth_routes(&router_, login_.get(), sessions_.get(), AuthRoutesConfig()));
        chain_.use(webhmi::http::guard_requests(webhmi::http::GuardConfig()));
        chain_.use(webhmi::http::authenticate(authenticator_.get()));
        handler_ = chain_.wrap([this](const Request& r) { return router_.dispatch(r); });
    }

    const OpenApiValidator& validator() const { return *validator_; }
    const Json& spec() const { return validator_->document(); }

    // Follows a chain of $refs to the object they name.
    Json deref(Json node) const {
        for (int depth = 0; depth < 8 && node.is_object() && node.contains("$ref"); ++depth) {
            node = validator().resolve(node["$ref"].get<std::string>());
        }
        return node;
    }

    Json component_response(const std::string& name) const {
        return deref(Json{{"$ref", "#/components/responses/" + name}});
    }

    std::vector<Operation> operations() const {
        static const std::set<std::string> kVerbs = {"get",   "put",     "post", "delete",
                                                     "patch", "options", "head", "trace"};
        std::vector<Operation> out;
        for (const auto& path : spec()["paths"].items()) {
            for (const auto& item : path.value().items()) {
                if (kVerbs.count(item.key()) != 0) {
                    out.push_back(Operation{upper(item.key()), path.key(), item.value()});
                }
            }
        }
        return out;
    }

    Operation operation(const std::string& method, const std::string& path) const {
        for (const Operation& op : operations()) {
            if (op.method == method && op.path == path) {
                return op;
            }
        }
        ADD_FAILURE() << method << " " << path << " is not in the document";
        return Operation();
    }

    // A request through the router alone, and one through the authenticator in front of it.
    Response post(const std::string& path, const std::string& body,
                  const std::string& from = "10.0.0.1") const {
        Request r;
        r.method         = Method::kPost;
        r.path           = path;
        r.body           = body;
        r.remote_address = from;
        return router_.dispatch(r);
    }
    Response login(const std::string& user, const std::string& password,
                   const std::string& from = "10.0.0.1") const {
        return post("/api/v1/auth/login", Json{{"user", user}, {"password", password}}.dump(),
                    from);
    }
    Response via_chain(Method method, const std::string& path, const std::string& cookie,
                       const std::string& host = "localhost:8080",
                       const std::vector<std::pair<std::string, std::string>>& more = {},
                       const std::string& body                                      = "") const {
        Request r;
        r.method         = method;
        r.path           = path;
        r.body           = body;
        r.remote_address = "10.0.0.1";
        r.headers.emplace_back("Host", host);
        if (!cookie.empty()) {
            r.headers.emplace_back("Cookie", cookie);
        }
        for (const auto& h : more) {
            r.headers.push_back(h);
        }
        return handler_(r);
    }
    // The `Cookie` header a client sends after a login that gave `response`.
    static std::string cookie_of(const Response& response) {
        const std::string set = header_of(response, "Set-Cookie");
        return set.substr(0, set.find(';'));
    }

    static Response send(const Router& router, const std::string& method, const std::string& path) {
        Request r;
        EXPECT_TRUE(webhmi::http::parse_method(method, &r.method)) << method;
        r.path = path;
        return router.dispatch(r);
    }
    Response send(const std::string& method, const std::string& path) const {
        return send(router_, method, path);
    }

    // What differs between `response` and the documented response `documented`
    // (a response object or a reference to one); empty if nothing does.
    std::vector<std::string> conformance(const Response& response, const Json& documented) const {
        std::vector<std::string> problems;
        const Json described = deref(documented);

        std::set<std::string> declared = {"content-type"};
        if (described.contains("headers")) {
            for (const auto& h : described["headers"].items()) {
                declared.insert(lower(h.key()));
                const auto value = response.header(h.key());
                if (!value.has_value()) {
                    problems.push_back("header '" + h.key() + "' is documented but not sent");
                    continue;
                }
                const Json header = deref(h.value());
                for (const std::string& p : validator().validate(
                         header["schema"], Json(std::string(*value)), "header " + h.key())) {
                    problems.push_back(p);
                }
            }
        }
        for (const auto& h : response.headers) {
            if (declared.count(lower(h.first)) == 0) {
                problems.push_back("header '" + h.first + "' is sent but not documented");
            }
        }

        if (!described.contains("content")) {
            if (!response.body.empty()) {
                problems.emplace_back("a body is sent where none is documented");
            }
            return problems;
        }
        if (described["content"].size() != 1) {
            problems.emplace_back("the contract test handles one media type per response");
            return problems;
        }
        const auto media = described["content"].begin();
        if (header_of(response, "Content-Type") != media.key()) {
            problems.push_back("Content-Type is '" + header_of(response, "Content-Type") +
                               "', documented as '" + media.key() + "'");
        }
        const Json body = Json::parse(response.body, nullptr, false);
        if (body.is_discarded()) {
            problems.emplace_back("the body is not JSON: " + response.body);
            return problems;
        }
        for (const std::string& p : validator().validate(media.value()["schema"], body)) {
            problems.push_back(p);
        }
        return problems;
    }

    // The response that `operation` documents for `status`.
    static Json documented(const Operation& operation, int status) {
        const std::string key = std::to_string(status);
        if (!operation.spec["responses"].contains(key)) {
            ADD_FAILURE() << operation.method << " " << operation.path << " does not document "
                          << status;
            return Json::object();
        }
        return operation.spec["responses"][key];
    }

    std::unique_ptr<OpenApiValidator> validator_;
    FakeBridge bridge_;
    Router router_;
    std::function<void()> hold_;  // run by the verifier, to keep a login in the middle of its check
    std::unique_ptr<webhmi::security::SessionStore> sessions_;
    std::unique_ptr<webhmi::security::LoginThrottle> throttle_;
    std::unique_ptr<webhmi::security::LoginService> login_;
    std::unique_ptr<webhmi::http::PasswordAuthenticator> authenticator_;
    webhmi::http::MiddlewareChain chain_;
    webhmi::http::Handler handler_;
};

void collect_refs(const Json& node, std::vector<std::string>* out) {
    if (node.is_object()) {
        for (const auto& item : node.items()) {
            if (item.key() == "$ref" && item.value().is_string()) {
                out->push_back(item.value().get<std::string>());
            } else {
                collect_refs(item.value(), out);
            }
        }
    } else if (node.is_array()) {
        for (const Json& element : node) {
            collect_refs(element, out);
        }
    }
}

}  // namespace

// ---- the document itself ---------------------------------------------------

TEST_F(ApiContract, TheDocumentIsWellFormed) {
    EXPECT_EQ(spec()["openapi"].get<std::string>().rfind("3.0.", 0), 0U);
    EXPECT_FALSE(spec()["info"]["title"].get<std::string>().empty());
    EXPECT_FALSE(spec()["info"]["version"].get<std::string>().empty());

    std::vector<std::string> refs;
    collect_refs(spec(), &refs);
    EXPECT_FALSE(refs.empty());
    for (const std::string& ref : refs) {
        EXPECT_FALSE(validator().resolve(ref).is_null()) << ref << " does not resolve";
    }

    std::set<std::string> ids;
    for (const Operation& op : operations()) {
        const std::string id = op.spec.value("operationId", std::string());
        EXPECT_FALSE(id.empty()) << op.method << " " << op.path << " has no operationId";
        EXPECT_TRUE(ids.insert(id).second) << "operationId " << id << " is used twice";
        EXPECT_EQ(op.path.rfind("/api/v1/", 0), 0U) << op.path << " is outside /api/v1";
        ASSERT_TRUE(op.spec.contains("responses")) << op.path;
        for (const auto& code : op.spec["responses"].items()) {
            EXPECT_TRUE(code.key().size() == 3 &&
                        code.key().find_first_not_of("0123456789") == std::string::npos)
                << "'" << code.key() << "' is not a status code";
            EXPECT_FALSE(deref(code.value()).value("description", std::string()).empty())
                << op.path << " " << code.key();
        }
    }
    EXPECT_FALSE(ids.empty());
}

TEST_F(ApiContract, TheValidatorUnderstandsEverySchemaTheDocumentUses) {
    std::size_t checked = 0;
    for (const auto& schema : spec()["components"]["schemas"].items()) {
        const auto problems = validator().unsupported(schema.value(), schema.key());
        EXPECT_TRUE(problems.empty()) << joined(problems);
        ++checked;
    }
    for (const auto& header : spec()["components"]["headers"].items()) {
        const auto problems = validator().unsupported(header.value()["schema"], header.key());
        EXPECT_TRUE(problems.empty()) << joined(problems);
        ++checked;
    }
    for (const auto& response : spec()["components"]["responses"].items()) {
        for (const auto& media : response.value()["content"].items()) {
            const auto problems = validator().unsupported(media.value()["schema"], response.key());
            EXPECT_TRUE(problems.empty()) << joined(problems);
            ++checked;
        }
    }
    EXPECT_GT(checked, 8U)
        << "the walk found almost nothing: is the document's layout as expected?";
}

TEST_F(ApiContract, EveryDocumentedResponseIsOneTheseTestsExercise) {
    // Exercised below: 200, 405 and 500 for each operation; 404 and 400 for the
    // router as a whole. A response added to the document without a test for it
    // would be a promise nothing checks, so adding one fails here.
    std::set<std::string> components;
    for (const auto& r : spec()["components"]["responses"].items()) {
        components.insert(r.key());
    }
    const std::set<std::string> expected = {"NotFound",     "MethodNotAllowed",     "BadRequest",
                                            "Forbidden",    "UnsupportedMediaType", "Unauthorized",
                                            "InternalError"};
    EXPECT_EQ(components, expected);

    // 403 is the Host and Origin check, in front of everything; 401 the authenticator's, in front
    // of every operation that needs a session; 415 is for an operation that takes a body, and the
    // other codes of the login are its own.
    const std::set<std::string> read                        = {"200", "401", "403", "405", "500"};
    const std::map<std::string, std::set<std::string>> want = {
        {"GET /api/v1/health", {"200", "403", "405", "500"}},
        {"GET /api/v1/version", read},
        {"GET /api/v1/status", read},
        {"GET /api/v1/auth/session", read},
        {"POST /api/v1/auth/logout", read},
        {"POST /api/v1/auth/login",
         {"200", "400", "401", "403", "405", "413", "415", "429", "500", "503"}},
        {"POST /api/v1/commands", {"202", "400", "401", "403", "405", "413", "415", "500", "503"}}};
    std::set<std::string> seen;
    for (const Operation& op : operations()) {
        std::set<std::string> codes;
        for (const auto& c : op.spec["responses"].items()) {
            codes.insert(c.key());
        }
        const std::string name = op.method + " " + op.path;
        seen.insert(name);
        const auto it = want.find(name);
        if (it == want.end()) {
            ADD_FAILURE() << name << " is documented and nothing here says what it answers";
            continue;
        }
        EXPECT_EQ(codes, it->second) << name;
    }
    EXPECT_EQ(seen.size(), want.size()) << "an operation of this table is not in the document";
}

// ---- the routes ------------------------------------------------------------

TEST_F(ApiContract, TheEndpointsServedAreTheEndpointsDocumented) {
    std::set<std::pair<std::string, std::string>> in_code;
    for (const auto& route : router_.routes()) {
        in_code.emplace(webhmi::http::to_string(route.first), route.second);
    }
    std::set<std::pair<std::string, std::string>> in_document;
    for (const Operation& op : operations()) {
        in_document.emplace(op.method, op.path);
    }
    EXPECT_EQ(in_code, in_document)
        << "left: what the code serves; right: what docs/api/openapi.json describes";
    EXPECT_FALSE(in_code.empty());
}

// ---- the responses ---------------------------------------------------------

TEST_F(ApiContract, EveryOperationAnswersAsDocumentedInEveryStateOfTheRtSide) {
    for (const Operation& op : operations()) {
        if (op.method != "GET") {
            // A request with a body, a cookie and a client address: the tests of the session and of
            // the commands.
            if (op.path.rfind("/api/v1/auth/", 0) != 0 && op.path != "/api/v1/commands") {
                ADD_FAILURE() << op.method << " " << op.path
                              << " is documented, and this test only knows how to call GET: extend "
                                 "it";
            }
            continue;
        }
        for (const auto& state : every_state()) {
            bridge_.set(state.second);
            const Response r = send(op.method, op.path);
            EXPECT_EQ(r.status, 200) << op.path << " with the RT side " << state.first;
            const auto problems = conformance(r, documented(op, 200));
            EXPECT_TRUE(problems.empty())
                << op.method << " " << op.path << " with the RT side " << state.first << ":"
                << joined(problems) << "\nbody: " << r.body;
        }
    }
}

TEST_F(ApiContract, EachDocumentedRtStateIsReachedAndNoOtherIsSent) {
    std::set<std::string> documented_states;
    for (const Json& s : spec()["components"]["schemas"]["RtState"]["enum"]) {
        documented_states.insert(s.get<std::string>());
    }
    std::set<std::string> produced;
    for (const auto& state : every_state()) {
        bridge_.set(state.second);
        const Json body            = Json::parse(send("GET", "/api/v1/status").body);
        const std::string reported = body["rt"]["state"].get<std::string>();
        EXPECT_EQ(reported, state.first);
        produced.insert(reported);
    }
    EXPECT_EQ(produced, documented_states);
}

TEST_F(ApiContract, TheLargestValuesStillFitTheDocumentedSchema) {
    BridgeSnapshot s           = live(0);
    const auto max64           = std::numeric_limits<std::uint64_t>::max();
    const auto max32           = std::numeric_limits<std::uint32_t>::max();
    s.status.cycle_count       = max64;
    s.status.worst_lateness_ns = max64;
    s.status.commands_applied  = max32;
    s.status.commands_rejected = max32;
    s.status.mode              = max32;
    s.status.flags             = max32;
    s.telemetry.queued         = max32;
    s.telemetry.dropped        = max32;
    s.telemetry.high_water     = max32;
    s.telemetry.capacity       = max32;
    s.status.timestamp_ns      = 0;
    s.read_at_ns               = max64;  // the oldest status there can be
    bridge_.set(s);

    const Response r = send("GET", "/api/v1/status");
    for (const Operation& op : operations()) {
        if (op.path == "/api/v1/status") {
            const auto problems = conformance(r, documented(op, 200));
            EXPECT_TRUE(problems.empty()) << joined(problems) << "\nbody: " << r.body;
        }
    }
}

TEST_F(ApiContract, AWrongMethodAnswersAsDocumentedWithTheAllowedMethodsListed) {
    for (const Operation& op : operations()) {
        std::set<std::string> allowed;
        for (const Operation& other : operations()) {
            if (other.path == op.path) {
                allowed.insert(other.method);
                if (other.method == "GET") {
                    allowed.insert("HEAD");  // answered from GET
                }
            }
        }
        for (const char* method : {"POST", "PUT", "PATCH", "DELETE", "OPTIONS"}) {
            if (allowed.count(method) != 0) {
                continue;
            }
            const Response r = send(method, op.path);
            EXPECT_EQ(r.status, 405) << method << " " << op.path;
            const auto problems = conformance(r, documented(op, 405));
            EXPECT_TRUE(problems.empty()) << method << " " << op.path << joined(problems);

            std::set<std::string> listed;
            std::istringstream in(header_of(r, "Allow"));
            for (std::string token; std::getline(in, token, ',');) {
                listed.insert(token.substr(token.find_first_not_of(' ')));
            }
            EXPECT_EQ(listed, allowed) << "Allow: " << header_of(r, "Allow");
        }
    }
}

TEST_F(ApiContract, AnUnknownPathAnswersAsDocumented) {
    for (const char* path :
         {"/", "/api", "/api/v1", "/api/v1/nothing", "/api/v1/status/", "/nope"}) {
        const Response r = send("GET", path);
        EXPECT_EQ(r.status, 404) << path;
        const auto problems = conformance(r, component_response("NotFound"));
        EXPECT_TRUE(problems.empty()) << path << joined(problems);
    }
}

TEST_F(ApiContract, AMalformedPathAnswersAsDocumented) {
    for (const char* path : {"/api/v1/%zz", "/api/v1/status%", "/%00"}) {
        const Response r = send("GET", path);
        EXPECT_EQ(r.status, 400) << path;
        const auto problems = conformance(r, component_response("BadRequest"));
        EXPECT_TRUE(problems.empty()) << path << joined(problems);
    }
}

TEST_F(ApiContract, AFailureInsideAnOperationAnswersAsDocumented) {
    // The status operation reads the bridge, so a reader that throws is a real
    // way to a 500 there.
    ThrowingBridge broken;
    Router router;
    ASSERT_TRUE(register_routes(&router, &broken, ApiConfig()));
    const Response r = send(router, "GET", "/api/v1/status");
    EXPECT_EQ(r.status, 500);
    for (const Operation& op : operations()) {
        const auto problems = conformance(r, documented(op, 500));
        EXPECT_TRUE(problems.empty()) << op.path << joined(problems);
        // Every operation documents the same shared response, since the router
        // gives every failure the same answer.
        EXPECT_EQ(op.spec["responses"]["500"]["$ref"], "#/components/responses/InternalError");
    }
}

TEST_F(ApiContract, TheAnswerToAFailureDoesNotDependOnWhichHandlerFailed) {
    Router router;
    ASSERT_TRUE(router.add(Method::kGet, "/api/v1/boom",
                           [](const Request&) -> Response { throw std::runtime_error("secret"); }));
    const Response r = send(router, "GET", "/api/v1/boom");
    EXPECT_EQ(r.status, 500);
    const auto problems = conformance(r, component_response("InternalError"));
    EXPECT_TRUE(problems.empty()) << joined(problems);
}

// ---- who is asking ---------------------------------------------------------

TEST_F(ApiContract, ALoginAnswersAsDocumentedAndTheSessionItGivesWorks) {
    const Operation login_op   = operation("POST", "/api/v1/auth/login");
    const Operation session_op = operation("GET", "/api/v1/auth/session");
    const Operation logout_op  = operation("POST", "/api/v1/auth/logout");

    const Response ok = login("ana", kPassword);
    ASSERT_EQ(ok.status, 200) << ok.body;
    auto problems = conformance(ok, documented(login_op, 200));
    EXPECT_TRUE(problems.empty()) << joined(problems) << "\nbody: " << ok.body;
    EXPECT_EQ(Json::parse(ok.body)["user"], "ana");
    EXPECT_EQ(Json::parse(ok.body)["role"], "operator");
    EXPECT_EQ(Json::parse(ok.body)["idle_timeout_s"], 900);

    const std::string cookie = cookie_of(ok);
    ASSERT_FALSE(cookie.empty());
    const Response session = via_chain(Method::kGet, "/api/v1/auth/session", cookie);
    ASSERT_EQ(session.status, 200) << session.body;
    problems = conformance(session, documented(session_op, 200));
    EXPECT_TRUE(problems.empty()) << joined(problems) << "\nbody: " << session.body;
    EXPECT_EQ(Json::parse(session.body)["user"], "ana");

    const Response out = via_chain(Method::kPost, "/api/v1/auth/logout", cookie);
    ASSERT_EQ(out.status, 200) << out.body;
    problems = conformance(out, documented(logout_op, 200));
    EXPECT_TRUE(problems.empty()) << joined(problems) << "\nbody: " << out.body;

    // The cookie that logged out is of no use any more.
    EXPECT_EQ(via_chain(Method::kGet, "/api/v1/auth/session", cookie).status, 401);
}

TEST_F(ApiContract, ARefusedLoginAnswersAsDocumented) {
    const Operation login_op = operation("POST", "/api/v1/auth/login");

    const Response wrong = login("ana", "wrong");
    EXPECT_EQ(wrong.status, 401);
    auto problems = conformance(wrong, documented(login_op, 401));
    EXPECT_TRUE(problems.empty()) << joined(problems) << "\nbody: " << wrong.body;
    const Response nobody = login("nobody", kPassword);
    EXPECT_EQ(nobody.status, 401);
    EXPECT_EQ(nobody.body, wrong.body) << "an unknown user is told apart from a wrong password";

    const Response bad = post("/api/v1/auth/login", R"({"user":"ana"})");
    EXPECT_EQ(bad.status, 400);
    problems = conformance(bad, documented(login_op, 400));
    EXPECT_TRUE(problems.empty()) << joined(problems) << "\nbody: " << bad.body;

    const Response big = post("/api/v1/auth/login", std::string(kMaxLoginBody + 1, 'x'));
    EXPECT_EQ(big.status, 413);
    problems = conformance(big, documented(login_op, 413));
    EXPECT_TRUE(problems.empty()) << joined(problems) << "\nbody: " << big.body;
}

TEST_F(ApiContract, ATooEagerClientAnswersAsDocumented) {
    const Operation login_op = operation("POST", "/api/v1/auth/login");
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(login("ana", "wrong", "10.9.9.9").status, 401) << i;
    }
    // Even the right password is not looked at now.
    const Response r = login("ana", kPassword, "10.9.9.9");
    EXPECT_EQ(r.status, 429) << r.body;
    const auto problems = conformance(r, documented(login_op, 429));
    EXPECT_TRUE(problems.empty()) << joined(problems) << "\nbody: " << r.body;
    EXPECT_EQ(header_of(r, "Retry-After"), "1");
    // Another client is not touched by it.
    EXPECT_EQ(login("ana", kPassword, "10.9.9.10").status, 200);
}

TEST_F(ApiContract, ALoginMadeWhileAnotherIsCheckedAnswersAsDocumented) {
    const Operation login_op = operation("POST", "/api/v1/auth/login");
    std::promise<void> inside;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<int> calls{0};
    hold_ = [&] {
        if (calls.fetch_add(1) == 0) {
            inside.set_value();
            released.wait();
        }
    };
    Response first;
    std::thread other([&] { first = login("ana", kPassword, "10.0.0.2"); });
    inside.get_future().wait();

    const Response busy = login("ana", kPassword, "10.0.0.3");
    release.set_value();
    other.join();

    EXPECT_EQ(first.status, 200);
    EXPECT_EQ(busy.status, 503) << busy.body;
    const auto problems = conformance(busy, documented(login_op, 503));
    EXPECT_TRUE(problems.empty()) << joined(problems) << "\nbody: " << busy.body;
    EXPECT_EQ(header_of(busy, "Retry-After"), "1");
}

TEST_F(ApiContract, TheLoginRequestSchemaIsWhatTheServerTakes) {
    const Json schema = deref(Json{{"$ref", "#/components/schemas/LoginRequest"}});
    const Json media =
        operation("POST", "/api/v1/auth/login").spec["requestBody"]["content"]["application/json"];
    EXPECT_EQ(media["schema"]["$ref"], "#/components/schemas/LoginRequest");

    // What the schema takes is not answered 400.
    for (const char* body : {R"({"user":"ana","password":"x"})", R"({"user":"","password":""})",
                             R"({"password":"x","user":"ana"})"}) {
        EXPECT_TRUE(validator().validate(schema, Json::parse(body)).empty()) << body;
        EXPECT_NE(post("/api/v1/auth/login", body).status, 400) << body;
    }
    // What it does not take is.
    for (const char* body :
         {R"({"user":"ana"})", R"({"password":"x"})", R"({"user":"ana","password":"x","x":1})",
          R"({"user":1,"password":"x"})", R"({"user":"ana","password":null})", R"([])", R"("ana")",
          R"(null)"}) {
        EXPECT_FALSE(validator().validate(schema, Json::parse(body)).empty()) << body;
        EXPECT_EQ(post("/api/v1/auth/login", body).status, 400) << body;
    }
    EXPECT_EQ(post("/api/v1/auth/login", "{not json").status, 400);
    EXPECT_EQ(post("/api/v1/auth/login", "").status, 400);
}

TEST_F(ApiContract, AnOtherHostOrSiteOrTypeOfBodyIsRefusedAsDocumented) {
    const Response in = login("ana", kPassword);
    ASSERT_EQ(in.status, 200);
    const std::string cookie = cookie_of(in);

    for (const Operation& op : operations()) {
        Method method{};
        ASSERT_TRUE(webhmi::http::parse_method(op.method, &method));
        // Whatever the operation, and with a session that is good: the Host is not served.
        const Response host = via_chain(method, op.path, cookie, "rebind.example:8080");
        EXPECT_EQ(host.status, 403) << op.method << " " << op.path;
        auto problems = conformance(host, documented(op, 403));
        EXPECT_TRUE(problems.empty()) << op.method << " " << op.path << joined(problems);
        EXPECT_EQ(Json::parse(host.body)["error"]["code"], "host_not_allowed");

        if (method != Method::kGet) {
            // A request that changes something, from a page of another site.
            const Response site = via_chain(method, op.path, cookie, "localhost:8080",
                                            {{"Origin", "http://evil.example"}});
            EXPECT_EQ(site.status, 403) << op.method << " " << op.path;
            problems = conformance(site, documented(op, 403));
            EXPECT_TRUE(problems.empty()) << op.method << " " << op.path << joined(problems);
            EXPECT_EQ(Json::parse(site.body)["error"]["code"], "origin_not_allowed");
        }
    }

    const Operation login_op = operation("POST", "/api/v1/auth/login");
    const std::string body   = Json{{"user", "ana"}, {"password", kPassword}}.dump();
    for (const char* type : {"text/plain", "application/x-www-form-urlencoded"}) {
        const Response r = via_chain(Method::kPost, login_op.path, "", "localhost:8080",
                                     {{"Content-Type", type}}, body);
        EXPECT_EQ(r.status, 415) << type;
        const auto problems = conformance(r, documented(login_op, 415));
        EXPECT_TRUE(problems.empty()) << type << joined(problems);
    }
    EXPECT_EQ(via_chain(Method::kPost, login_op.path, "", "localhost:8080",
                        {{"Content-Type", "application/json"}}, body)
                  .status,
              200);
}

// ---- the commands ----------------------------------------------------------

TEST_F(ApiContract, ACommandAnswersAsDocumentedInEveryWayItCanEnd) {
    const Operation op = operation("POST", "/api/v1/commands");
    const Response in  = login("ana", kPassword);
    ASSERT_EQ(in.status, 200);
    const std::string cookie                                         = cookie_of(in);
    const std::vector<std::pair<std::string, std::string>> json_body = {
        {"Content-Type", "application/json"}};
    const auto send_command = [&](const std::string& body) {
        return via_chain(Method::kPost, op.path, cookie, "localhost:8080", json_body, body);
    };
    const auto check = [&](const Response& r, int status, const char* what) {
        EXPECT_EQ(r.status, status) << what << ": " << r.body;
        const auto problems = conformance(r, documented(op, status));
        EXPECT_TRUE(problems.empty()) << what << joined(problems) << "\nbody: " << r.body;
    };

    bridge_.set(live(2000000));
    const Response queued = send_command(R"({"type":"set_mode","argument":2})");
    check(queued, 202, "queued");
    EXPECT_EQ(Json::parse(queued.body)["id"], 1);
    ASSERT_EQ(bridge_.sent_commands().size(), 1U);
    EXPECT_EQ(bridge_.sent_commands()[0].argument, 2);

    const Response invalid = send_command(R"({"type":"set_mode","argument":4})");
    check(invalid, 400, "refused by the contract");
    EXPECT_EQ(Json::parse(invalid.body)["error"]["code"], "invalid_command");
    check(send_command("not json"), 400, "not JSON");

    check(send_command(std::string(300, ' ') + R"({"type":"nop"})"), 413, "too big");

    bridge_.set_command_outcome(CommandOutcome::kQueueFull);
    const Response full = send_command(R"({"type":"nop"})");
    check(full, 503, "queue full");
    EXPECT_EQ(Json::parse(full.body)["error"]["code"], "queue_full");
    EXPECT_EQ(header_of(full, "Retry-After"), "1");
    bridge_.set_command_outcome(CommandOutcome::kQueued);

    bridge_.set(BridgeSnapshot());
    const Response gone = send_command(R"({"type":"nop"})");
    check(gone, 503, "no RT side");
    EXPECT_EQ(Json::parse(gone.body)["error"]["code"], "rt_unavailable");
    EXPECT_EQ(header_of(gone, "Retry-After"), "1");

    const Response text = via_chain(Method::kPost, op.path, cookie, "localhost:8080",
                                    {{"Content-Type", "text/plain"}}, R"({"type":"nop"})");
    check(text, 415, "not JSON by type");

    const Response viewer_in = login("bob", kPassword);
    ASSERT_EQ(viewer_in.status, 200);
    const Response refused = via_chain(Method::kPost, op.path, cookie_of(viewer_in),
                                       "localhost:8080", json_body, R"({"type":"nop"})");
    check(refused, 403, "a viewer");
    EXPECT_EQ(Json::parse(refused.body)["error"]["code"], "forbidden");
    EXPECT_EQ(bridge_.sent_commands().size(), 1U) << "what was refused was not sent";
}

TEST_F(ApiContract, TheCommandRequestSchemaIsWhatTheServerTakes) {
    const Json schema = deref(Json{{"$ref", "#/components/schemas/CommandRequest"}});
    const Json media =
        operation("POST", "/api/v1/commands").spec["requestBody"]["content"]["application/json"];
    EXPECT_EQ(media["schema"]["$ref"], "#/components/schemas/CommandRequest");

    bridge_.set(live(2000000));
    // What the schema takes is queued ...
    for (const char* body :
         {R"({"type":"nop"})", R"({"type":"nop","argument":0})", R"({"type":"reset_counters"})",
          R"({"type":"reset_counters","argument":0})", R"({"type":"set_mode"})",
          R"({"type":"set_mode","argument":0})", R"({"type":"set_mode","argument":3})",
          R"({"argument":2,"type":"set_mode"})"}) {
        EXPECT_TRUE(validator().validate(schema, Json::parse(body)).empty()) << body;
        EXPECT_EQ(post("/api/v1/commands", body).status, 202) << body;
    }
    // ... and what it does not take is not.
    for (const char* body :
         {R"({"type":"nop","argument":1})", R"({"type":"reset_counters","argument":3})",
          R"({"type":"set_mode","argument":4})", R"({"type":"set_mode","argument":-1})",
          R"({"type":"set_mode","argument":1.0})", R"({"type":"set_mode","argument":"1"})",
          R"({"type":"reboot"})", R"({"type":"nop","extra":1})", R"({"argument":1})", R"({})",
          R"([])", R"("nop")", R"(null)", R"({"type":null})"}) {
        EXPECT_FALSE(validator().validate(schema, Json::parse(body)).empty()) << body;
        EXPECT_EQ(post("/api/v1/commands", body).status, 400) << body;
    }
}

TEST_F(ApiContract, TheDocumentSaysWhichOperationsNeedASessionAndTheServerAgrees) {
    EXPECT_EQ(spec()["security"], (Json::array({Json{{"cookieAuth", Json::array()}}})))
        << "the default is: a session is needed";
    const Json scheme = spec()["components"]["securitySchemes"]["cookieAuth"];
    EXPECT_EQ(scheme["type"], "apiKey");
    EXPECT_EQ(scheme["in"], "cookie");
    EXPECT_EQ(scheme["name"], webhmi::http::kSessionCookie);

    std::set<std::string> open;
    for (const Operation& op : operations()) {
        const bool documented_open = op.spec.contains("security") && op.spec["security"].empty();
        Method method{};
        ASSERT_TRUE(webhmi::http::parse_method(op.method, &method));
        EXPECT_EQ(documented_open, webhmi::http::access_for(method, op.path).open)
            << op.method << " " << op.path << ": the document and the authenticator differ";
        if (documented_open) {
            open.insert(op.method + " " + op.path);
            continue;
        }
        // Without a session: 401, as documented.
        const Response r = via_chain(method, op.path, "");
        EXPECT_EQ(r.status, 401) << op.method << " " << op.path;
        const auto problems = conformance(r, documented(op, 401));
        EXPECT_TRUE(problems.empty())
            << op.method << " " << op.path << joined(problems) << "\nbody: " << r.body;
    }
    const std::set<std::string> expected = {"GET /api/v1/health", "POST /api/v1/auth/login"};
    EXPECT_EQ(open, expected) << "what is open to anyone is a decision, not an accident";
}

// ---- the contract test has to be able to fail ------------------------------

class ApiContractNegativeControls : public ApiContract {
protected:
    // A response to GET /api/v1/status, as parsed JSON, to be damaged.
    Json status_body() {
        bridge_.set(live(2000000));
        return Json::parse(send("GET", "/api/v1/status").body);
    }
    Json status_operation_200() const {
        for (const Operation& op : operations()) {
            if (op.path == "/api/v1/status") {
                return op.spec["responses"]["200"];
            }
        }
        return Json::object();
    }
    // What the contract says about `body` sent as the status response.
    std::vector<std::string> verdict(const Json& body) const {
        Response r = send("GET", "/api/v1/status");
        r.body     = body.dump();
        return conformance(r, status_operation_200());
    }
};

TEST_F(ApiContractNegativeControls, TheUndamagedResponseIsAccepted) {
    const auto problems = verdict(status_body());
    EXPECT_TRUE(problems.empty()) << joined(problems);
}

TEST_F(ApiContractNegativeControls, AnExtraFieldIsCaught) {
    Json top     = status_body();
    top["extra"] = 1;
    EXPECT_FALSE(verdict(top).empty()) << "at the top level";

    Json nested           = status_body();
    nested["rt"]["extra"] = 1;
    EXPECT_FALSE(verdict(nested).empty()) << "inside rt";

    Json deep                  = status_body();
    deep["telemetry"]["extra"] = 1;
    EXPECT_FALSE(verdict(deep).empty()) << "inside telemetry";
}

TEST_F(ApiContractNegativeControls, AMissingFieldIsCaught) {
    for (const char* key : {"rt", "status", "telemetry"}) {
        Json body = status_body();
        body.erase(key);
        EXPECT_FALSE(verdict(body).empty()) << key;
    }
    Json body = status_body();
    body["status"].erase("cycle_count");
    EXPECT_FALSE(verdict(body).empty());
}

TEST_F(ApiContractNegativeControls, AWrongTypeOrValueIsCaught) {
    Json state           = status_body();
    state["rt"]["state"] = "broken";
    EXPECT_FALSE(verdict(state).empty()) << "a state that is not documented";

    Json age            = status_body();
    age["rt"]["age_ms"] = -1;
    EXPECT_FALSE(verdict(age).empty()) << "a negative age";

    Json text                     = status_body();
    text["status"]["cycle_count"] = "123";
    EXPECT_FALSE(verdict(text).empty()) << "a number sent as text";

    Json fraction                     = status_body();
    fraction["status"]["cycle_count"] = 1.5;
    EXPECT_FALSE(verdict(fraction).empty()) << "an integer sent as a fraction";

    Json negative                   = status_body();
    negative["telemetry"]["queued"] = -3;
    EXPECT_FALSE(verdict(negative).empty());
}

TEST_F(ApiContractNegativeControls, TheWrongHeadersAreCaught) {
    Response r = send("GET", "/api/v1/status");
    r.set_header("Cache-Control", "max-age=60");
    EXPECT_FALSE(conformance(r, status_operation_200()).empty()) << "a cacheable status";

    Response extra = send("GET", "/api/v1/status");
    extra.set_header("X-Undocumented", "1");
    EXPECT_FALSE(conformance(extra, status_operation_200()).empty())
        << "a header not in the document";

    Response bare = send("GET", "/api/v1/status");
    bare.headers.clear();
    EXPECT_FALSE(conformance(bare, status_operation_200()).empty()) << "no headers at all";

    Response typed = send("GET", "/api/v1/status");
    typed.set_header("Content-Type", "text/plain");
    EXPECT_FALSE(conformance(typed, status_operation_200()).empty()) << "the wrong media type";
}

TEST_F(ApiContractNegativeControls, ABodyThatIsNotJsonIsCaught) {
    Response r = send("GET", "/api/v1/status");
    r.body     = "<html>oops</html>";
    EXPECT_FALSE(conformance(r, status_operation_200()).empty());
    r.body = "";
    EXPECT_FALSE(conformance(r, status_operation_200()).empty());
}

TEST_F(ApiContractNegativeControls, AResponseOfAnotherEndpointOrErrorIsNotTakenForThisOne) {
    const Response health = send("GET", "/api/v1/health");
    EXPECT_FALSE(conformance(health, status_operation_200()).empty());
    const Response missing = send("GET", "/api/v1/nothing");
    EXPECT_FALSE(conformance(missing, status_operation_200()).empty());
    EXPECT_TRUE(conformance(missing, component_response("NotFound")).empty());
}
