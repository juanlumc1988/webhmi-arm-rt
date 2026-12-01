// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/daemon/daemon.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "webhmi/api/routes.h"
#include "webhmi/api/shm_bridge_reader.h"
#include "webhmi/bridge/shm_region.h"
#include "webhmi/config/config.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/limits.h"
#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/server.h"
#include "webhmi/http/static_site.h"
#include "webhmi/http/types.h"
#include "webhmi/platform/apply_resources.h"

namespace webhmi {
namespace daemon {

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
    const auto say = [&](config::LogLevel level, const std::string& line) {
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
    if (dependencies_.os != nullptr) {
        const platform::ApplyReport applied = platform::apply_resources(config, dependencies_.os);
        for (const platform::AppliedStep& step : applied.steps) {
            if (step.result.ok) {
                say(config::LogLevel::kInfo, "applied: " + step.what);
            }
        }
        if (!applied.ok()) {
            return fail("cannot apply the resource settings: " + applied.failure());
        }
    }

    if (!bridge::SharedRegion::valid_name(config.bridge.region.c_str())) {
        return fail("'" + config.bridge.region +
                    "' is not a region name (a '/', then letters, digits, '.', '_' or '-')");
    }

    // Everything is built into locals and only moved into the members once it has
    // all worked, so that a failure leaves the object as it was.
    std::string reason;
    std::unique_ptr<http::IAuthenticator> authenticator =
        dependencies_.auth_factory(config.auth.mode, &reason);
    if (!authenticator) {
        return fail(reason);
    }

    http::StaticSite site;
    if (!config.frontend.static_dir.empty()) {
        http::LoadReport report;
        if (!site.load_directory(config.frontend.static_dir, http::StaticLimits(), &report,
                                 &reason)) {
            return fail(reason);
        }
        say(config::LogLevel::kInfo, "front end: " + std::to_string(report.files) + " files, " +
                                         std::to_string(report.bytes) + " bytes, from " +
                                         config.frontend.static_dir);
        for (const std::string& skipped : report.skipped) {
            say(config::LogLevel::kWarn, "front end: left out " + skipped);
        }
    }

    api::ShmBridgeReader::Options reader_options;
    reader_options.region_name = config.bridge.region;
    auto reader                = std::make_unique<api::ShmBridgeReader>(reader_options);

    http::Router router;
    api::ApiConfig api_config;
    api_config.stale_after_ms = config.bridge.stale_after_ms;
    if (!api::register_routes(&router, reader.get(), api_config)) {
        return fail("the API routes could not be registered");
    }

    reader_        = std::move(reader);
    authenticator_ = std::move(authenticator);
    site_          = std::move(site);
    router_        = std::move(router);
    if (!config.frontend.static_dir.empty()) {
        router_.set_fallback(site_.handler());
    }

    // The order of the steps is the order a request meets them: the cheap
    // refusals first, then who is asking. (The audit step goes outermost when
    // there is a sink to write to: E6.4.)
    http::MiddlewareChain chain;
    chain.use(http::limit_requests(http::LimitsConfig()));
    chain.use(http::authenticate(authenticator_.get()));
    handler_ =
        chain.wrap([this](const http::Request& request) { return router_.dispatch(request); });

    // The limits of the profile, as the server takes them.
    http::ServerConfig server;
    server.host             = config.server.listen;
    server.port             = config.server.port;
    server.threads          = config.server.threads;
    server.max_connections  = config.server.max_connections;
    server.max_body_bytes   = config.server.max_body_bytes;
    server.read_timeout_ms  = config.server.read_timeout_ms;
    server.write_timeout_ms = config.server.write_timeout_ms;
    server.idle_timeout_ms  = config.server.idle_timeout_ms;
    if (!server_.start(server, handler_, &reason)) {
        handler_ = http::Handler();
        return fail(reason);
    }
    return true;
}

void Daemon::stop() {
    server_.stop();
}

}  // namespace daemon
}  // namespace webhmi
