// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/audit.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

#include "webhmi/http/middleware.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

namespace {

std::uint64_t steady_microseconds() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

}  // namespace

Middleware audit_requests(IAuditSink* sink, AuditClock clock) {
    if (!clock) {
        clock = steady_microseconds;
    }
    return [sink, clock = std::move(clock)](const Request& request, const Handler& next) {
        const std::uint64_t started = clock();
        // The steps after this one write who it was into the note, which they find in their copy.
        Request noted     = request;
        noted.note        = std::make_shared<RequestNote>();
        Response response = next(noted);
        if (sink != nullptr) {
            AuditEvent event;
            event.remote_address         = request.remote_address;
            event.method                 = request.method;
            event.path                   = request.path.substr(0, kMaxAuditPath);
            event.status                 = response.status;
            const std::uint64_t finished = clock();
            event.duration_us            = finished >= started ? finished - started : 0;
            event.user                   = noted.note->user;
            event.session                = noted.note->session;
            try {
                sink->record(event);
            } catch (...) {  // NOLINT(bugprone-empty-catch): a record that cannot be kept must not
                             // change the answer
            }
        }
        return response;
    };
}

}  // namespace http
}  // namespace webhmi
