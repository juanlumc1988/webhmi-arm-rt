// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Maps a request to the handler that answers it. It belongs to the application,
// not to any HTTP library: the adapter of a given server only translates its
// own request and response types to and from ours and hands the request here.
// That keeps the routing rules (what is a 404, what a 405, how a path is
// decoded) the same whichever server is behind it, and testable without a
// network.
//
// Routes are fixed before the server starts and the router is not changed
// afterwards, so dispatch() may be called from several threads at once; the
// handlers must be safe to call that way too.

#ifndef WEBHMI_HTTP_ROUTER_H
#define WEBHMI_HTTP_ROUTER_H

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

using Handler = std::function<Response(const Request&)>;

class Router {
public:
    // Registers `handler` for `method` on `pattern`. A pattern is a path of
    // '/'-separated segments, each either literal text or `{name}`, which
    // matches any one non-empty segment and exposes it, decoded, as
    // Request::params["name"]:
    //
    //     /api/v1/health
    //     /api/v1/items/{id}/history
    //
    // A literal segment beats a `{name}` at the same position, whatever the
    // order they were registered in. Returns false, registering nothing, if the
    // pattern is malformed (no leading '/', an empty or unclosed {}, a segment
    // that mixes text and a parameter, the same parameter name twice) or the
    // same method and pattern were already registered.
    bool add(Method method, const std::string& pattern, Handler handler);

    // The handler for a request whose path no route has, instead of the 404:
    // what serves the front end's files, while the routes are the API. It is
    // called with the request as received, whatever its method (so HEAD is the
    // handler's to answer), and never for a path that has a route: a wrong
    // method on an API path is still a 405, not a file lookup. An empty handler
    // removes it. Set it before the server starts, like the routes.
    void set_fallback(Handler handler);

    // Finds the handler for the request and runs it.
    //
    //   400  the path is not a path (no leading '/', or bad percent-encoding)
    //   404  no route has this path (and there is no fallback handler)
    //   405  a route has this path but not this method; with an Allow header
    //   500  the handler (or the fallback) threw
    //
    // HEAD is answered from the GET route of the same path, with the body
    // dropped and Content-Length set to what it would have been. Errors are the
    // JSON body of Response::error.
    Response dispatch(Request request) const;

    // The routes registered, as (method, pattern) in registration order. For
    // tests and documentation to compare with what the API says it offers.
    std::vector<std::pair<Method, std::string>> routes() const;

private:
    struct Route {
        Method method;
        std::string pattern;
        std::vector<std::string> segments;  // "{name}" kept as written
        Handler handler;
    };

    // True if the route's pattern matches `segments`; fills `params` if so.
    static bool matches(const Route& route, const std::vector<std::string>& segments,
                        std::map<std::string, std::string>* params);

    std::vector<Route> routes_;
    Handler fallback_;
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_ROUTER_H
