// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The web side as one object: the reader of the bridge, the API, the front end,
// the chain of middleware and the server, wired together as webhmid runs them.
// main() is only this plus signals, so that everything it does can be done, and
// tested, in a process of its own.
//
//     request -> limits -> authentication -> router -> API
//                                                   \-> (no route) front end
//
// Starting does not need the real-time process. The reader attaches to the shared
// region when it appears, and again if the process restarts, and until then the
// status says so (rt.state "disconnected"): the interface has to be there to show
// that the other side is not.

#ifndef WEBHMI_DAEMON_DAEMON_H
#define WEBHMI_DAEMON_DAEMON_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "webhmi/api/shm_bridge_reader.h"
#include "webhmi/daemon/options.h"
#include "webhmi/http/auth.h"
#include "webhmi/http/httplib_server.h"
#include "webhmi/http/router.h"
#include "webhmi/http/static_site.h"

namespace webhmi {
namespace daemon {

class Daemon {
public:
    // `log` gets the lines the daemon has to say (what it loaded, what it left
    // out). Called from the thread that calls start(). The default says nothing.
    using Log = std::function<void(const std::string&)>;

    // Makes the authenticator for a mode named in the options. The default is the
    // one in http/auth.h; a different one is for tests, which prove that what an
    // authenticator refuses is refused for the API and the front end alike.
    using AuthFactory = std::function<std::unique_ptr<http::IAuthenticator>(const std::string& mode,
                                                                            std::string* error)>;

    explicit Daemon(Log log = Log(), AuthFactory auth_factory = http::make_authenticator);
    ~Daemon();
    Daemon(const Daemon&)            = delete;
    Daemon& operator=(const Daemon&) = delete;

    // Builds everything and starts listening. False, with the reason in `*error`,
    // if it cannot: a bad region name, an authentication mode that does not
    // exist, a front-end directory that cannot be read or is empty or too big, an
    // address that cannot be listened on. Nothing is left running then.
    bool start(const DaemonOptions& options, std::string* error);

    // Stops serving (finishing the requests in progress) and returns. Safe to
    // call when not running, and more than once.
    void stop();

    bool running() const { return server_.running(); }

    // The port listened on: what --port 0 became.
    std::uint16_t port() const { return server_.port(); }

private:
    Log log_;
    AuthFactory auth_factory_;

    // Declared in the order they are needed in, so that the server, which uses
    // all the others, is destroyed first; stop() does it explicitly anyway.
    std::unique_ptr<api::ShmBridgeReader> reader_;
    std::unique_ptr<http::IAuthenticator> authenticator_;
    http::StaticSite site_;
    http::Router router_;
    http::Handler handler_;
    http::HttplibServer server_;
};

}  // namespace daemon
}  // namespace webhmi

#endif  // WEBHMI_DAEMON_DAEMON_H
