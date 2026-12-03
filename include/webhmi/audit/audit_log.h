// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The record of who asked what (docs/adr/0008, section 6): one line of JSON per event, in a file.
//
//   {"seq":12,"ts":"2026-12-03T10:15:00.123Z","type":"request","addr":"10.0.0.7","method":"POST",
//    "path":"/api/v1/auth/login","status":200,"user":"ana","us":41200}
//   {"seq":13,"ts":"...","type":"command","user":"ana","addr":"10.0.0.7","id":5,
//    "cmd":"set_mode","arg":2,"result":"queued"}
//   {"seq":14,"ts":"...","type":"gap","dropped":17}
//
// It never makes a thread that serves a request wait. `record()` takes a short mutex, adds to a
// queue that cannot grow beyond `queue_entries`, and returns; a writer thread takes what is queued
// and writes it without holding the mutex. If the disk is slow, or full, or gone, the queue fills
// and events are dropped and counted, and the next line that is written says how many ("gap"), so
// that a hole in the record is a visible one. The events that were taken off the queue and then
// could not be written are counted in that line too.
//
// The record is ASCII: a byte above 0x7e in what a client sent is written as \u00XX, so that
// nothing a client sends can end the line, close the string or fill the file with anything else.
// What is recorded is the metadata of a request and never its contents: not the body, not the
// headers, not the query.
#ifndef WEBHMI_AUDIT_AUDIT_LOG_H
#define WEBHMI_AUDIT_AUDIT_LOG_H

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "webhmi/http/audit.h"

namespace webhmi {
namespace audit {

// Where the lines go. Called by the writer thread only, with whole lines.
class IAuditOutput {
public:
    IAuditOutput()                               = default;
    IAuditOutput(const IAuditOutput&)            = delete;
    IAuditOutput& operator=(const IAuditOutput&) = delete;
    virtual ~IAuditOutput()                      = default;

    // Writes `lines` (complete lines, each ending in '\n'). False if they could not be: they are
    // then lost and counted. Never throws.
    virtual bool write(std::string_view lines) = 0;
};

// A file that is never replaced under the process, written by appending, that is moved aside
// when it would pass `max_bytes`: `path` becomes `path.1`, `path.1` becomes `path.2`, and the
// one that would be `path.<keep+1>` is removed. Mode 0600, and a path that is a symbolic link is
// refused. A write that fails closes the file, and it is opened again at the next write at least
// a second later.
class RotatingFile final : public IAuditOutput {
public:
    struct Options {
        std::string path;
        std::uint64_t max_bytes = std::uint64_t{1} << 20;
        std::uint32_t keep      = 4;  // rotated files kept, besides the current one
    };
    using Clock = std::function<std::uint64_t()>;  // milliseconds, monotonic

    explicit RotatingFile(const Options& options, Clock clock = Clock());
    ~RotatingFile() override;

    // Opens the file now, so that a path that cannot be written is found at the start and not at
    // the first event.
    bool open(std::string* error);

    bool write(std::string_view lines) override;

    std::uint64_t rotations() const;

private:
    bool open_locked(std::string* error);
    bool rotate_locked();
    void close_locked();

    const Options options_;
    const Clock clock_;
    mutable std::mutex mutex_;
    int fd_                    = -1;
    std::uint64_t size_        = 0;
    std::uint64_t retry_at_ms_ = 0;
    bool failed_               = false;
    std::uint64_t rotations_   = 0;
};

struct AuditOptions {
    // `changes`: what changes something (every method but GET and HEAD) and every refusal (401,
    // 403, 413, 414, 415, 429, 431). `all`: every request.
    bool all_requests         = false;
    std::size_t queue_entries = 1024;
    // After a write that failed, how long the writer waits before it tries again. What is
    // queued meanwhile is kept up to `queue_entries` and the rest is dropped.
    std::uint32_t retry_ms = 1000;
};

struct AuditCounters {
    std::uint64_t queued         = 0;  // events taken in
    std::uint64_t written        = 0;  // lines written, gap lines included
    std::uint64_t dropped        = 0;  // events refused because the queue was full
    std::uint64_t write_failures = 0;  // events lost because the output refused them
    std::uint64_t skipped        = 0;  // requests that `changes` leaves out
};

// What a command was and what became of it: the one place that sends commands writes this.
struct CommandAudit {
    std::string user;
    std::string remote_address;
    std::uint32_t id = 0;
    std::string type;  // "set_mode" ...
    std::int64_t argument = 0;
    std::string result;  // "queued", "queue_full", "rt_unavailable", "invalid"
};

// Where the one place that sends commands says what it did (the endpoint of the API; the log
// below is the one that writes them down).
class ICommandSink {
public:
    ICommandSink()                               = default;
    ICommandSink(const ICommandSink&)            = delete;
    ICommandSink& operator=(const ICommandSink&) = delete;
    virtual ~ICommandSink()                      = default;

    // Quick, and from several threads at once, like IAuditSink::record().
    virtual void record_command(const CommandAudit& command) = 0;
};

class AuditLog final : public http::IAuditSink, public ICommandSink {
public:
    using WallClock = std::function<std::int64_t()>;  // milliseconds since the Unix epoch

    // `output` is not owned and must outlive the log.
    AuditLog(IAuditOutput* output, const AuditOptions& options, WallClock clock = WallClock());
    ~AuditLog() override;

    // Starts the writer thread. False if it cannot be made.
    bool start(std::string* error);
    // Writes what is queued and stops the thread. Safe to repeat.
    void stop();

    // ---- http::IAuditSink
    void record(const http::AuditEvent& event) override;

    // A command is always recorded, whatever `requests` says.
    void record_command(const CommandAudit& command) override;

    AuditCounters counters() const;

private:
    struct Item {
        enum class Kind { kRequest, kCommand } kind = Kind::kRequest;
        std::int64_t time_ms                        = 0;
        http::AuditEvent request;
        CommandAudit command;
    };

    void enqueue(Item item);
    void run();
    std::string format(const Item& item, std::uint64_t seq) const;
    std::string format_gap(std::uint64_t dropped, std::int64_t time_ms, std::uint64_t seq) const;

    IAuditOutput* const output_;
    const AuditOptions options_;
    const WallClock clock_;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Item> queue_;
    std::uint64_t dropped_unreported_ = 0;
    bool stopping_                    = false;
    AuditCounters counters_;
    std::thread thread_;
    std::uint64_t seq_ = 0;  // the writer thread's alone
};

}  // namespace audit
}  // namespace webhmi

#endif  // WEBHMI_AUDIT_AUDIT_LOG_H
