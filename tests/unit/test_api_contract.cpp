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

#include <cstddef>
#include <cstdint>
#include <exception>
#include <fstream>
#include <ios>
#include <limits>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "http_test_util.h"
#include "webhmi/api/bridge_reader.h"
#include "webhmi/api/fake_bridge.h"
#include "webhmi/api/routes.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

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
    const std::set<std::string> expected = {"NotFound", "MethodNotAllowed", "BadRequest",
                                            "InternalError"};
    EXPECT_EQ(components, expected);

    for (const Operation& op : operations()) {
        std::set<std::string> codes;
        for (const auto& c : op.spec["responses"].items()) {
            codes.insert(c.key());
        }
        const std::set<std::string> want = {"200", "405", "500"};
        EXPECT_EQ(codes, want) << op.method << " " << op.path;
    }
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
            ADD_FAILURE() << op.method << " " << op.path
                          << " is documented, and this test only knows how to call GET: extend it";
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
