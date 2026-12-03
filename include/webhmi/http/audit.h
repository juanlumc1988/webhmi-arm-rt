// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The step of the chain that keeps a record of who asked what and what they were
// told. It is the outermost step, so what it records is what the client actually
// received: a request refused by the limits or by authentication is in it too.
//
// What is recorded is the metadata of each request and never its contents: not
// the body, not the headers (they carry credentials), not the query (it may carry
// anything). A sink that writes to a file or to the journal, without ever making a
// thread that serves requests wait for it (E6.4), is a separate piece of work;
// this is the hook it plugs into.

#ifndef WEBHMI_HTTP_AUDIT_H
#define WEBHMI_HTTP_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "webhmi/http/middleware.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

struct AuditEvent {
    std::string remote_address;
    Method method = Method::kGet;
    std::string path;  // as received, percent-encoded, without the query; cut at kMaxAuditPath
    int status                = 0;  // what the client was sent
    std::uint64_t duration_us = 0;
    std::string user;           // who the session was of, if there was one
    std::uint64_t session = 0;  // and which
};

// A path longer than this is recorded cut here: a log line has a size.
constexpr std::size_t kMaxAuditPath = 512;

class IAuditSink {
public:
    IAuditSink()                             = default;
    IAuditSink(const IAuditSink&)            = delete;
    IAuditSink& operator=(const IAuditSink&) = delete;
    virtual ~IAuditSink()                    = default;

    // Called by the thread that served the request, after the response is known,
    // and from several threads at once. It must return quickly and not wait for
    // anything slow: a thread held here is a request not being served. What it
    // throws is caught and ignored, since a failure to keep a record must not
    // change the answer.
    virtual void record(const AuditEvent& event) = 0;
};

// Keeps the events in memory, for tests and for whatever wants to look at them.
class RecordingAuditSink final : public IAuditSink {
public:
    void record(const AuditEvent& event) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        events_.push_back(event);
    }
    std::vector<AuditEvent> events() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return events_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<AuditEvent> events_;
};

// Microseconds on a monotonic clock. Replaceable, so tests control the time.
using AuditClock = std::function<std::uint64_t()>;

// The step. `sink` must outlive the chain. A null sink records nothing.
Middleware audit_requests(IAuditSink* sink, AuditClock clock = AuditClock());

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_AUDIT_H
