// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/daemon/daemon.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "webhmi/api/auth_routes.h"
#include "webhmi/api/command_routes.h"
#include "webhmi/api/routes.h"
#include "webhmi/api/shm_bridge_reader.h"
#include "webhmi/audit/audit_log.h"
#include "webhmi/bridge/shm_region.h"
#include "webhmi/config/config.h"
#include "webhmi/http/audit.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/auth_password.h"
#include "webhmi/http/forwarded.h"
#include "webhmi/http/guard.h"
#include "webhmi/http/limits.h"
#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/security_headers.h"
#include "webhmi/http/server.h"
#include "webhmi/http/static_site.h"
#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"
#include "webhmi/net/address.h"
#include "webhmi/platform/apply_resources.h"
#include "webhmi/security/credentials.h"
#include "webhmi/security/login.h"
#include "webhmi/security/password.h"
#include "webhmi/security/role.h"
#include "webhmi/security/session.h"
#include "webhmi/telemetry/hub.h"
#include "webhmi/telemetry/pump.h"

namespace webhmi {
namespace daemon {

namespace {

// Where the telemetry WebSocket is (docs/api/telemetry-websocket.md).
constexpr const char* kTelemetryPath = "/api/v1/telemetry";

// What the end of the chain says to make_hub(): a status that no response has, and the header that
// carries the session the authentication step found.
constexpr int kLetThrough         = 101;
constexpr const char* kSessionKey = "X-Admitted-Session";

// With nothing to send, or nobody to send it to, there is no endpoint and no pump.
bool telemetry_enabled(const config::Config& config) {
    return config.telemetry.rate_hz > 0 && config.telemetry.max_websockets > 0;
}

// What a plain GET of the WebSocket's path is answered: this is not where a page reads, and a
// 404 would say that nothing is here.
http::Response upgrade_required(const http::Request& /*request*/) {
    http::Response response = http::Response::error(
        426, "upgrade_required", "this is a WebSocket: connect to it with ws:// and not GET");
    response.set_header("Upgrade", "websocket");
    response.set_header("Connection", "Upgrade");
    return response;
}

// How often the thread of a connection comes round to write what has been queued for it: twice in
// the period of the telemetry, so that a frame waits for the thread for a fraction of it, and no
// more than every 5 ms (a wake-up for each connection) nor less than every 100 ms.
std::uint32_t drain_interval_ms(std::uint32_t rate_hz) {
    constexpr std::uint32_t kLeast = 5;
    constexpr std::uint32_t kMost  = 100;
    const std::uint32_t period_ms  = rate_hz == 0 ? kMost : 1000U / rate_hz;
    return std::min(std::max(period_ms / 2U, kLeast), kMost);
}

// The limits of the profile, as the server takes them.
http::ServerConfig server_config(const config::Config& config, bool telemetry) {
    http::ServerConfig server;
    server.host                 = config.server.listen;
    server.port                 = config.server.port;
    server.threads              = config.server.threads;
    server.max_connections      = config.server.max_connections;
    server.max_body_bytes       = config.server.max_body_bytes;
    server.read_timeout_ms      = config.server.read_timeout_ms;
    server.write_timeout_ms     = config.server.write_timeout_ms;
    server.idle_timeout_ms      = config.server.idle_timeout_ms;
    server.max_websockets       = telemetry ? config.telemetry.max_websockets : 0U;
    server.ws_drain_interval_ms = drain_interval_ms(config.telemetry.rate_hz);
    return server;
}

// The clients of the telemetry. Who may connect is decided by the same chain of middleware as every
// other request (limits, authentication): a request that gets to its end is let through, and the
// answer of the step that stopped it is the refusal.
std::shared_ptr<telemetry::Hub> make_hub(const config::Config& config,
                                         const http::MiddlewareChain& chain,
                                         security::SessionStore* sessions) {
    telemetry::HubOptions options;
    if (sessions != nullptr) {
        // A connection ends with the session it was admitted under (docs/adr/0008); a ping of the
        // client is use of the session, so that a page that only watches does not idle out.
        options.session_alive = [sessions](std::uint64_t id) { return sessions->alive(id); };
        options.session_touch = [sessions](std::uint64_t id) { return sessions->touch(id); };
    }
    options.slow_client    = config.telemetry.slow_client == config::SlowClientPolicy::kDisconnect
                                 ? telemetry::SlowClientPolicy::kDisconnect
                                 : telemetry::SlowClientPolicy::kDrop;
    options.slow_client_ms = config.telemetry.slow_client_ms;
    // What the end of the chain says is only for this function: the session the authentication
    // step found travels in a header of a response that is never sent.
    const http::Handler admit = chain.wrap([](const http::Request& request) {
        http::Response response;
        response.status = kLetThrough;
        response.set_header(kSessionKey, std::to_string(request.identity.session));
        return response;
    });
    return std::make_shared<telemetry::Hub>(options, [admit](const http::Request& request) {
        http::Response answer = admit(request);
        if (answer.status != kLetThrough) {
            return http::WsAdmission::refused(std::move(answer));
        }
        const auto session = answer.header(kSessionKey);
        return http::WsAdmission::accepted(session
                                               ? static_cast<std::uint64_t>(std::strtoull(
                                                     std::string(*session).c_str(), nullptr, 10))
                                               : 0);
    });
}

using Say = std::function<void(config::LogLevel, const std::string&)>;

// Who may ask (docs/adr/0008): nobody is asked (mode none: every request is anonymous), or a login
// and sessions (mode password: the users are read now, and a file that is not right stops the
// start).
struct AuthParts {
    std::unique_ptr<http::IAuthenticator> authenticator;
    std::unique_ptr<security::SessionStore> sessions;
    std::unique_ptr<security::LoginThrottle> throttle;
    std::unique_ptr<security::LoginService> login;
};

bool build_auth(const config::Config& config, const Daemon::Dependencies& dependencies,
                const Say& say, AuthParts* parts, std::string* reason) {
    security::Role anonymous = security::Role::kViewer;
    security::parse_role(config.auth.anonymous_role, &anonymous);
    if (config.auth.mode != "password") {
        parts->authenticator = dependencies.auth_factory(config.auth.mode, anonymous, reason);
        return parts->authenticator != nullptr;
    }
    security::Credentials users;
    if (!security::Credentials::load_file(config.auth.credentials_file, &users, reason)) {
        return false;
    }
    security::SessionConfig session_config;
    session_config.idle_s       = config.auth.session_idle_s;
    session_config.max_s        = config.auth.session_max_s;
    session_config.max_sessions = config.auth.max_sessions;
    parts->sessions             = std::make_unique<security::SessionStore>(session_config);
    parts->throttle             = std::make_unique<security::LoginThrottle>();
    parts->login                = std::make_unique<security::LoginService>(
        std::move(users), parts->sessions.get(), parts->throttle.get(),
        dependencies.verify_password ? dependencies.verify_password
                                                    : security::LoginService::Verify(security::verify_password));
    parts->authenticator = std::make_unique<http::PasswordAuthenticator>(parts->sessions.get());
    if (!net::is_loopback_name(config.server.listen)) {
        say(config::LogLevel::kWarn,
            "listening on " + config.server.listen +
                " without TLS: the passwords and the session cookie travel in clear. Put a "
                "proxy that terminates TLS in front, and keep this on the loopback "
                "(deploy/README.md)" +
                (config.auth.cookie_secure
                     ? "; auth.cookie_secure is on, so a browser will not keep the cookie "
                       "over plain http"
                     : ""));
    }
    return true;
}

// The front end, read once: nothing is left to a request that would not be on the disk.
bool load_site(const config::Config& config, const Say& say, http::StaticSite* site,
               std::string* reason) {
    if (config.frontend.static_dir.empty()) {
        return true;
    }
    http::LoadReport report;
    if (!site->load_directory(config.frontend.static_dir, http::StaticLimits(), &report, reason)) {
        return false;
    }
    say(config::LogLevel::kInfo, "front end: " + std::to_string(report.files) + " files, " +
                                     std::to_string(report.bytes) + " bytes, from " +
                                     config.frontend.static_dir);
    for (const std::string& skipped : report.skipped) {
        say(config::LogLevel::kWarn, "front end: left out " + skipped);
    }
    return true;
}

// The record of who asked what. A path that cannot be written stops the start: a record that was
// asked for must not be quietly missing. The log is declared after the file it writes to, so it is
// destroyed (its thread joined) first.
struct AuditParts {
    std::unique_ptr<audit::RotatingFile> output;
    std::unique_ptr<audit::AuditLog> log;
};

bool build_audit(const config::Config& config, AuditParts* parts, std::string* reason) {
    if (config.audit.path.empty()) {
        return true;
    }
    audit::RotatingFile::Options file_options;
    file_options.path      = config.audit.path;
    file_options.max_bytes = config.audit.max_bytes;
    file_options.keep      = config.audit.keep;
    parts->output          = std::make_unique<audit::RotatingFile>(file_options);
    if (!parts->output->open(reason)) {
        return false;
    }
    audit::AuditOptions audit_options;
    audit_options.all_requests  = config.audit.requests == config::AuditRequests::kAll;
    audit_options.queue_entries = config.audit.queue_entries;
    parts->log = std::make_unique<audit::AuditLog>(parts->output.get(), audit_options);
    return parts->log->start(reason);
}

// Every route, in the one place that says which there are. The command route is the one way a page
// sends a command to the RT side (docs/adr/0008, section 8): the access table says who may, and
// without a session of the operator role a request does not get to it.
bool register_all_routes(http::Router* router, api::ShmBridgeReader* reader,
                         const config::Config& config, const AuthParts& auth,
                         audit::ICommandSink* audit, bool telemetry, std::string* reason) {
    api::ApiConfig api_config;
    api_config.stale_after_ms = config.bridge.stale_after_ms;
    if (!api::register_routes(router, reader, api_config)) {
        *reason = "the API routes could not be registered";
        return false;
    }
    api::AuthRoutesConfig auth_routes;
    auth_routes.cookie_secure = config.auth.cookie_secure;
    if (!api::register_auth_routes(router, auth.login.get(), auth.sessions.get(), auth_routes)) {
        *reason = "the authentication routes could not be registered";
        return false;
    }
    if (telemetry && !router->add(http::Method::kGet, kTelemetryPath, upgrade_required)) {
        *reason = "the telemetry route could not be registered";
        return false;
    }
    api::CommandRoutesConfig command_routes;
    command_routes.stale_after_ms = config.bridge.stale_after_ms;
    if (!api::register_command_routes(router, reader, reader, command_routes, audit)) {
        *reason = "the command route could not be registered";
        return false;
    }
    return true;
}

// The order of the steps is the order a request meets them (docs/adr/0008): whose request it is,
// the headers every answer has (so that the refusals of the steps after have them), the cheap
// refusals, what a browser can be made to do, and then who is asking. The audit step is second, so
// that what it records is the address that was resolved and what the client was told, the refusals
// of the steps after it included.
http::MiddlewareChain build_chain(const config::Config& config, audit::AuditLog* audit,
                                  http::IAuthenticator* authenticator) {
    http::MiddlewareChain chain;
    if (config.server.trust_forwarded_for) {
        chain.use(http::resolve_client_address());
    }
    if (audit != nullptr) {
        chain.use(http::audit_requests(audit));
    }
    chain.use(http::add_security_headers());
    chain.use(http::limit_requests(http::LimitsConfig()));
    http::GuardConfig guard;
    guard.allowed_hosts   = config.server.allowed_hosts;
    guard.allowed_origins = config.auth.allowed_origins;
    chain.use(http::guard_requests(guard));
    chain.use(http::authenticate(authenticator));
    return chain;
}

}  // namespace

Daemon::Daemon() = default;

Daemon::Daemon(Dependencies dependencies) : dependencies_(std::move(dependencies)) {}

Daemon::~Daemon() {
    stop();
}

bool Daemon::start(const config::Config& config, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    const Say say = [&](config::LogLevel level, const std::string& line) {
        // error is the lowest number: a line is shown if it is at least as serious as the level.
        if (dependencies_.log && level <= config.log.level) {
            dependencies_.log(level, line);
        }
    };
    if (server_.running()) {
        return fail("already running");
    }
    // A configuration that was not made by load_config() may not have been checked.
    const std::vector<config::Diagnostic> problems = config::validate(config);
    if (!problems.empty()) {
        return fail("the configuration is not valid: " + config::format(problems.front()));
    }

    // First, before anything exists to be affected and before the server's threads do: all of
    // what the daemon does then runs under the limits, and its threads inherit the rest.
    if (!apply_process_resources(config, error)) {
        return false;
    }

    if (!bridge::SharedRegion::valid_name(config.bridge.region.c_str())) {
        return fail("'" + config.bridge.region +
                    "' is not a region name (a '/', then letters, digits, '.', '_' or '-')");
    }

    // Everything is built into locals and only moved into the members once it has
    // all worked, so that a failure leaves the object as it was.
    std::string reason;
    AuthParts auth;
    if (!build_auth(config, dependencies_, say, &auth, &reason)) {
        return fail(reason);
    }
    http::StaticSite site;
    if (!load_site(config, say, &site, &reason)) {
        return fail(reason);
    }

    api::ShmBridgeReader::Options reader_options;
    reader_options.region_name = config.bridge.region;
    auto reader                = std::make_unique<api::ShmBridgeReader>(reader_options);

    AuditParts recorded;
    if (!build_audit(config, &recorded, &reason)) {
        return fail(reason);
    }

    const bool telemetry = telemetry_enabled(config);
    http::Router router;
    if (!register_all_routes(&router, reader.get(), config, auth, recorded.log.get(), telemetry,
                             &reason)) {
        return fail(reason);
    }

    reader_        = std::move(reader);
    authenticator_ = std::move(auth.authenticator);
    sessions_      = std::move(auth.sessions);
    throttle_      = std::move(auth.throttle);
    login_         = std::move(auth.login);
    // The old log, if there was one, is destroyed (its thread joined) before its file.
    audit_log_.reset();
    audit_output_ = std::move(recorded.output);
    audit_log_    = std::move(recorded.log);
    site_         = std::move(site);
    router_       = std::move(router);
    if (!config.frontend.static_dir.empty()) {
        router_.set_fallback(site_.handler());
    }

    const http::MiddlewareChain chain = build_chain(config, audit_log_.get(), authenticator_.get());
    handler_ =
        chain.wrap([this](const http::Request& request) { return router_.dispatch(request); });
    hub_ = telemetry ? make_hub(config, chain, sessions_.get()) : nullptr;
    // A null handler takes the endpoint away, as a daemon started again without telemetry needs.
    const auto abandon = [&](const std::string& why) {
        hub_.reset();
        handler_ = http::Handler();
        if (audit_log_ != nullptr) {
            audit_log_->stop();
        }
        return fail(why);
    };
    if (!server_.set_websocket(kTelemetryPath, hub_, &reason)) {
        return abandon(reason);
    }

    if (!server_.start(server_config(config, telemetry), handler_, &reason)) {
        return abandon(reason);
    }

    // The pump is made last, once the server is listening: it is a thread that runs under what was
    // applied, and one that the system may refuse (a limit on the tasks of the process).
    if (telemetry) {
        if (!start_pump(config, &reason)) {
            server_.stop();
            return abandon(reason);
        }
        say(config::LogLevel::kInfo,
            "telemetry: " + std::to_string(config.telemetry.rate_hz) + " Hz to up to " +
                std::to_string(config.telemetry.max_websockets) + " clients at " + kTelemetryPath);
    }
    if (audit_log_ != nullptr) {
        say(config::LogLevel::kInfo,
            "audit: " + std::string(config::to_string(config.audit.requests)) + " to " +
                config.audit.path);
    }
    return true;
}

bool Daemon::apply_process_resources(const config::Config& config, std::string* error) const {
    if (dependencies_.os == nullptr) {
        return true;
    }
    const platform::ApplyReport applied = platform::apply_resources(config, dependencies_.os);
    for (const platform::AppliedStep& step : applied.steps) {
        // error is the lowest number: a line is shown if it is at least as serious as the level.
        if (step.result.ok && dependencies_.log && config::LogLevel::kInfo <= config.log.level) {
            dependencies_.log(config::LogLevel::kInfo, "applied: " + step.what);
        }
    }
    if (!applied.ok()) {
        if (error != nullptr) {
            *error = "cannot apply the resource settings: " + applied.failure();
        }
        return false;
    }
    return true;
}

bool Daemon::start_pump(const config::Config& config, std::string* error) {
    telemetry::PumpOptions options;
    options.rate_hz = config.telemetry.rate_hz;
    pump_           = std::make_unique<telemetry::Pump>(reader_.get(), hub_.get(), options);
    if (pump_->start(error)) {
        return true;
    }
    pump_.reset();
    return false;
}

void Daemon::stop() {
    if (pump_ != nullptr) {
        pump_->stop();  // first: nothing more is given to the clients the server is about to end
    }
    server_.stop();
    if (audit_log_ != nullptr) {
        audit_log_->stop();  // after the server: the last requests are in what it writes
    }
}

}  // namespace daemon
}  // namespace webhmi
