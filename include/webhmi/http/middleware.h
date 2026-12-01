// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// A chain of steps every request passes through on its way to the router, and
// every response on its way back: the place for what applies to every endpoint
// (who may ask, how much may be asked, what is kept a record of) so that no
// endpoint has to remember to do it and the server does not have to be opened
// again when authentication arrives (E6).
//
//     request  ->  audit  ->  limits  ->  auth  ->  router
//     response <-  audit  <-  limits  <-  auth  <-  router
//
// A step is a function of the request and of `next`, the rest of the chain. It
// may call `next` (once, normally) and return what comes back, changed or not;
// or it may not call it, and return a response of its own: that is how a step
// refuses a request, and nothing after it then runs. The first step added is the
// outermost: it sees the request first and the final response last, which is
// what lets the audit step record what the client actually received, refusals
// included.
//
// A step that throws is the same as one that answers 500: the exception is
// caught at that step, so the steps outside it still see a response. A step
// that fails does not let the request through.
//
// Once built, the chain is only read, so it may be called from several threads
// at once; the steps must be safe to call that way.

#ifndef WEBHMI_HTTP_MIDDLEWARE_H
#define WEBHMI_HTTP_MIDDLEWARE_H

#include <functional>
#include <vector>

#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

// `next` runs the rest of the chain and the router. Valid only for the call.
using Middleware = std::function<Response(const Request& request, const Handler& next)>;

class MiddlewareChain {
public:
    // Adds a step inside those added before it (nearer the router). An empty
    // function is ignored.
    void use(Middleware middleware);

    // The handler that runs the chain and ends in `terminal` (the router). It
    // holds a copy of the steps as they are now: steps added afterwards are not
    // in it, and the chain may be reused to build another.
    Handler wrap(Handler terminal) const;

    std::size_t size() const { return steps_.size(); }

private:
    std::vector<Middleware> steps_;
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_MIDDLEWARE_H
