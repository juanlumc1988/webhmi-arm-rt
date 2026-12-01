// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/daemon/daemon.h"

#include <memory>
#include <string>
#include <utility>

#include "webhmi/api/routes.h"
#include "webhmi/api/shm_bridge_reader.h"
#include "webhmi/bridge/shm_region.h"
#include "webhmi/daemon/options.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/limits.h"
#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/server.h"
#include "webhmi/http/static_site.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace daemon {

Daemon::Daemon(Log log, AuthFactory auth_factory)
    : log_(std::move(log)), auth_factory_(std::move(auth_factory)) {}

Daemon::~Daemon() {
    stop();
}

bool Daemon::start(const DaemonOptions& options, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    const auto say = [this](const std::string& line) {
        if (log_) {
            log_(line);
        }
    };
    if (server_.running()) {
        return fail("already running");
    }
    if (!bridge::SharedRegion::valid_name(options.region.c_str())) {
        return fail("'" + options.region +
                    "' is not a region name (a '/', then letters, digits, '.', '_' or '-')");
    }

    // Everything is built into locals and only moved into the members once it has
    // all worked, so that a failure leaves the object as it was.
    std::string reason;
    std::unique_ptr<http::IAuthenticator> authenticator = auth_factory_(options.auth, &reason);
    if (!authenticator) {
        return fail(reason);
    }

    http::StaticSite site;
    if (!options.static_dir.empty()) {
        http::LoadReport report;
        if (!site.load_directory(options.static_dir, http::StaticLimits(), &report, &reason)) {
            return fail(reason);
        }
        say("front end: " + std::to_string(report.files) + " files, " +
            std::to_string(report.bytes) + " bytes, from " + options.static_dir);
        for (const std::string& skipped : report.skipped) {
            say("front end: left out " + skipped);
        }
    }

    api::ShmBridgeReader::Options reader_options;
    reader_options.region_name = options.region;
    auto reader                = std::make_unique<api::ShmBridgeReader>(reader_options);

    http::Router router;
    api::ApiConfig api_config;
    api_config.stale_after_ms = options.stale_after_ms;
    if (!api::register_routes(&router, reader.get(), api_config)) {
        return fail("the API routes could not be registered");
    }

    reader_        = std::move(reader);
    authenticator_ = std::move(authenticator);
    site_          = std::move(site);
    router_        = std::move(router);
    if (!options.static_dir.empty()) {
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

    http::ServerConfig config;
    config.host    = options.listen;
    config.port    = options.port;
    config.threads = options.threads;
    if (!server_.start(config, handler_, &reason)) {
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
