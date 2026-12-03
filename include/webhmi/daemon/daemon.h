// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The web side as one object: the reader of the bridge, the API, the front end, the chain of
// middleware and the server, wired together as webhmid runs them, from a resolved
// configuration (config/config.h). main() is only this plus the command line and signals, so
// that everything it does can be done, and tested, in a process of its own.
//
//     request -> limits -> authentication -> router -> API
//                                                   \-> (no route) front end
//
// What the configuration asks of the process is put into effect first, before anything
// else exists and before the server's threads do (platform/apply_resources.h): the limits
// on files and memory, the size of the stacks, the CPUs, the policy and the niceness, so that
// all of the daemon, the loading of the front end included, runs under them, and its threads
// inherit them. A setting that cannot be put into effect stops the start: a daemon that was
// asked to leave the real-time side its CPUs and could not does not run as if it had. Nor does
// it run if the system will not give it its threads: that is an error of start(), not an abort.
//
// The limits of the profile reach the server too: how many connections it holds at once
// (the next is closed), how long it waits for a client to read and write and between
// requests, and how large a request body may be.
//
// Starting does not need the real-time process. The reader attaches to the shared region
// when it appears, and again if the process restarts, and until then the status says so
// (rt.state "disconnected"): the interface has to be there to show that the other side is
// not.
//
// The telemetry (docs/adr/0007): with telemetry.rate_hz and telemetry.max_websockets above 0 the
// daemon also serves a WebSocket at /api/v1/telemetry, behind the same limits and authentication
// as every other request, and runs a pump that takes the RT side's events off the ring at that rate
// and gives the latest of each signal to the clients. A thread for the pump, and one for each
// WebSocket connection (up to max_websockets) beyond the serving ones: the limits of the process
// (the memory floor, TasksMax=) count them.

#ifndef WEBHMI_DAEMON_DAEMON_H
#define WEBHMI_DAEMON_DAEMON_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "webhmi/api/shm_bridge_reader.h"
#include "webhmi/audit/audit_log.h"
#include "webhmi/config/config.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/httplib_server.h"
#include "webhmi/http/router.h"
#include "webhmi/http/static_site.h"
#include "webhmi/platform/os_resources.h"
#include "webhmi/security/login.h"
#include "webhmi/security/role.h"
#include "webhmi/security/session.h"
#include "webhmi/telemetry/hub.h"
#include "webhmi/telemetry/pump.h"

namespace webhmi {
namespace daemon {

class Daemon {
public:
    // `log` gets the lines the daemon has to say, each with its level, and is not
    // called for one below the level the configuration sets. Called from the thread
    // that calls start(). The default says nothing.
    using Log = std::function<void(config::LogLevel level, const std::string&)>;

    // Makes the authenticator for a mode named in the configuration. The default is the
    // one in http/auth.h; a different one is for tests, which prove that what an
    // authenticator refuses is refused for the API and the front end alike.
    // (The mode `password` is not made by it: that one needs the users and the sessions, and the
    // daemon builds it.)
    using AuthFactory = std::function<std::unique_ptr<http::IAuthenticator>(
        const std::string& mode, security::Role anonymous, std::string* error)>;

    struct Dependencies {
        Log log;
        AuthFactory auth_factory = http::make_authenticator;

        // How a password is checked against its hash. Empty is the real check, which costs
        // seconds on a small core; the tests of what surrounds the check put a quick one.
        security::LoginService::Verify verify_password;

        // What puts the resource settings into effect on the process. Null applies none: the
        // tests of the daemon in a process of their own use that, or a fake; the program passes
        // the real one. It is not owned, and must outlive the daemon.
        platform::IOsResources* os = nullptr;
    };

    Daemon();
    explicit Daemon(Dependencies dependencies);
    ~Daemon();
    Daemon(const Daemon&)            = delete;
    Daemon& operator=(const Daemon&) = delete;

    // Applies the resources, builds everything and starts listening. False, with the reason
    // in `*error`, if it cannot: a setting that cannot be put into effect, a bad region name,
    // an authentication mode that does not exist, a front-end directory that cannot be read
    // or is empty or too big, an address that cannot be listened on. Nothing is left running
    // then (the settings that were applied stay: they only restrict).
    bool start(const config::Config& config, std::string* error);

    // Stops serving (finishing the requests in progress) and returns. Safe to
    // call when not running, and more than once.
    void stop();

    bool running() const { return server_.running(); }

    // The port listened on: what a port of 0 became.
    std::uint16_t port() const { return server_.port(); }

    // The clients of the telemetry and what has been done about them; null if there is no
    // telemetry.
    const telemetry::Hub* telemetry_hub() const { return hub_.get(); }
    telemetry::PumpCounters telemetry_counters() const {
        return pump_ ? pump_->counters() : telemetry::PumpCounters();
    }

    // What the audit log has taken in, written and dropped; zeros if there is none.
    audit::AuditCounters audit_counters() const {
        return audit_log_ ? audit_log_->counters() : audit::AuditCounters();
    }

private:
    // The steps of start(), each of which says why it failed.
    bool apply_process_resources(const config::Config& config, std::string* error) const;
    bool start_pump(const config::Config& config, std::string* error);

    Dependencies dependencies_;

    // Declared in the order they are needed in, so that the server, which uses
    // all the others, is destroyed first; stop() does it explicitly anyway.
    std::unique_ptr<api::ShmBridgeReader> reader_;
    std::unique_ptr<http::IAuthenticator> authenticator_;
    std::unique_ptr<security::SessionStore> sessions_;  // password mode
    std::unique_ptr<security::LoginThrottle> throttle_;
    std::unique_ptr<security::LoginService> login_;
    // The record of who asked what, when there is a path for it. The log is destroyed before the
    // file it writes to, and both after the server whose threads call it.
    std::unique_ptr<audit::RotatingFile> audit_output_;
    std::unique_ptr<audit::AuditLog> audit_log_;
    http::StaticSite site_;
    http::Router router_;
    http::Handler handler_;
    std::shared_ptr<telemetry::Hub> hub_;  // also held by the server, which calls it
    http::HttplibServer server_;
    std::unique_ptr<telemetry::Pump> pump_;  // after the server: stopped before it
};

}  // namespace daemon
}  // namespace webhmi

#endif  // WEBHMI_DAEMON_DAEMON_H
