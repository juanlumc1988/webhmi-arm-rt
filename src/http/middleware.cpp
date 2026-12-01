// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/middleware.h"

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

namespace {

struct Stack {
    std::vector<Middleware> steps;
    Handler terminal;
};

Response failure() {
    return Response::error(500, "internal_error", "the request could not be processed");
}

// Runs step `index` and, through `next`, the ones after it. A throw is turned
// into a 500 here, at the step that threw, so that the steps outside it still
// get a response to look at.
Response run(const Stack& stack, std::size_t index, const Request& request) {
    try {
        if (index == stack.steps.size()) {
            return stack.terminal(request);
        }
        const Handler next = [&stack, index](const Request& r) { return run(stack, index + 1, r); };
        return stack.steps[index](request, next);
    } catch (...) {
        return failure();
    }
}

}  // namespace

void MiddlewareChain::use(Middleware middleware) {
    if (middleware) {
        steps_.push_back(std::move(middleware));
    }
}

Handler MiddlewareChain::wrap(Handler terminal) const {
    auto stack = std::make_shared<const Stack>(Stack{steps_, std::move(terminal)});
    return [stack](const Request& request) { return run(*stack, 0, request); };
}

}  // namespace http
}  // namespace webhmi
