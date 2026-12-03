// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The configuration of the web side, as a value, and how it is made.
//
// A configuration is a resource profile (profiles.h) with the file's overrides on
// top of it. The profile says what the daemon does by default on a machine of a
// given kind (dedicated cores, shared with real-time work, or very tight); the
// file says where this machine differs. Nothing is read from anywhere else, and
// nothing has a default of its own in code: every value a Config holds came from
// a profile or from the file, so there is one place to read to know what runs.
//
// The file is JSON (D4), read strictly, because a configuration that is silently
// misread is worse than one that is refused:
//
//   - no comments, no trailing commas, no `null`;
//   - a key twice in one object is an error (JSON allows it, and which one wins
//     is not something a person editing a file should have to know);
//   - a key that is not known is an error, not ignored: `"thread": 4` must not
//     quietly leave the threads at 2;
//   - a value of the wrong type, or out of range, is an error that says which
//     key and what is allowed.
//
// Failures are returned, never thrown, and many at once, so that fixing a file is a round
// or two and not one error at a time: first every problem of reading the file (syntax,
// types, keys that are not known or are repeated), and, once the file reads, every
// problem of range and of settings that contradict each other. The second group is held
// back until the first is gone because it is judged on the values that were read, and a
// value that could not be read would make it say things that are not so.
//
// This is the pure core: no file is opened and no setting is applied here. Reading the
// file, and laying the options of the command line over it, is daemon/options.h; applying
// affinity, priority, limits and the rest to the process is platform/apply_resources.h.

#ifndef WEBHMI_CONFIG_CONFIG_H
#define WEBHMI_CONFIG_CONFIG_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace webhmi {
namespace config {

// What a file may be at most: far more than any configuration needs, and a bound
// on what a mistake (the wrong file) can make the daemon read.
constexpr std::size_t kMaxConfigBytes = std::size_t{64} * 1024;

// The stack of each thread the daemon creates: the serving ones, one for each WebSocket
// connection that may be open (they hold a thread each), the listening one, the telemetry
// pump and the main one. A limit on the memory of the process counts
// them (the data limit is on address space, and a stack is address space), so the floor of
// that limit is made of them, and so the daemon sets this size for its threads itself
// (platform::IOsResources::set_thread_stack) before it creates one, and does not take the
// one the process was started with: `ulimit -s`, which is not the daemon's to know, is the
// size glibc gives a thread, and a floor that held at 8 MiB did not at 16.
constexpr std::uint64_t kThreadStackBytes = std::uint64_t{8} * 1024 * 1024;

// The profile used when the file does not name one.
constexpr const char* kDefaultProfile = "shared";

enum class SchedulerPolicy {
    kOther,  // SCHED_OTHER: the normal one
    kBatch,  // SCHED_BATCH: for work that does not need to be woken quickly
    kIdle    // SCHED_IDLE: only when nothing else wants the CPU
    // Real-time policies are not offered: the web side must never compete with
    // the real-time one.
};

enum class LogLevel { kError, kWarn, kInfo, kDebug };

// What the telemetry does with a client that cannot take its frames (docs/adr/0007): kDrop replaces
// its frames by newer ones, and counts them, for as long as it is slow; kDisconnect also closes its
// connection once it has been unable to take frames for telemetry.slow_client_ms.
enum class SlowClientPolicy { kDrop, kDisconnect };

// What the audit log keeps of the requests (docs/adr/0008, section 6): kChanges is what is not GET
// or HEAD and every refusal; kAll is every request. A command is kept either way.
enum class AuditRequests { kChanges, kAll };

const char* to_string(SchedulerPolicy policy);
const char* to_string(SlowClientPolicy policy);
const char* to_string(AuditRequests requests);
const char* to_string(LogLevel level);

struct ServerSettings {
    std::string listen;
    std::uint16_t port             = 0;
    std::uint32_t threads          = 0;  // requests served at once
    std::uint32_t max_connections  = 0;  // open connections, WebSockets included
    std::uint32_t max_body_bytes   = 0;
    std::uint32_t read_timeout_ms  = 0;
    std::uint32_t write_timeout_ms = 0;
    std::uint32_t idle_timeout_ms  = 0;  // 0 closes a connection after each response
    // Names a request's Host may have (docs/adr/0008): empty means localhost, 127.0.0.1 and ::1,
    // and a server that does not listen on the loopback has to say.
    std::vector<std::string> allowed_hosts;
    // Behind a proxy on this machine: the client's address is the last X-Forwarded-For entry.
    bool trust_forwarded_for = false;
};

struct BridgeSettings {
    std::string region;  // the shared-memory region of the real-time process
    std::uint32_t stale_after_ms = 0;
};

struct FrontendSettings {
    std::string static_dir;  // empty: only the API is served
};

struct AuthSettings {
    std::string mode;                  // "none" or "password" (docs/adr/0008)
    std::string credentials_file;      // password mode: the users; empty in mode none
    std::string anonymous_role;        // mode none: "viewer" or "operator", what a request may do
    std::uint32_t session_idle_s = 0;  // a session ends after this long without use
    std::uint32_t session_max_s  = 0;  // and this long after the login, used or not
    std::uint32_t max_sessions   = 0;  // the table is this big; the least recently used goes
    bool cookie_secure           = true;       // the session cookie is for HTTPS only
    std::vector<std::string> allowed_origins;  // besides the Host's own, for the Origin check
};

struct AuditSettings {
    std::string path;  // an absolute path; empty keeps no record
    AuditRequests requests      = AuditRequests::kChanges;
    std::uint64_t max_bytes     = 0;  // the file is moved aside when it would pass this
    std::uint32_t keep          = 0;  // and this many of the old ones are kept
    std::uint32_t queue_entries = 0;  // events waiting for the disk; the next ones are dropped
};

struct TelemetrySettings {
    std::uint32_t rate_hz        = 0;  // 0: no telemetry is pushed
    std::uint32_t max_websockets = 0;  // 0: no WebSocket is served

    SlowClientPolicy slow_client = SlowClientPolicy::kDrop;
    std::uint32_t slow_client_ms = 5000;  // how long a client may be unable to take frames
};

struct ResourceSettings {
    // CPUs the web side may run on; empty leaves it where the system puts it.
    std::vector<std::uint32_t> cpu_affinity;
    SchedulerPolicy scheduler = SchedulerPolicy::kOther;
    std::uint32_t nice        = 0;  // 0 to 19: never above normal priority
    // In-process cap on the memory taken; 0 is none. The hard limit is the
    // service manager's (MemoryMax=), this is a second line.
    std::uint64_t memory_limit_bytes = 0;
};

struct LogSettings {
    LogLevel level = LogLevel::kInfo;
};

struct Config {
    std::string profile;  // the profile it was made from
    ServerSettings server;
    BridgeSettings bridge;
    FrontendSettings frontend;
    AuthSettings auth;
    AuditSettings audit;
    TelemetrySettings telemetry;
    ResourceSettings resources;
    LogSettings log;
};

// One thing wrong, and where: `path` is the key as written in the file
// ("server.threads", "resources.cpu_affinity[1]"), empty for the document as a
// whole.
struct Diagnostic {
    std::string path;
    std::string message;
};

// "server.threads: must be from 1 to 64", or just the message for the document.
std::string format(const Diagnostic& diagnostic);

struct LoadResult {
    Config config;                     // meaningful only if ok()
    std::vector<Diagnostic> problems;  // in order of path, none if all is well

    bool ok() const { return problems.empty(); }
};

// The configuration a file's text describes: the profile it names (the default
// one if it names none) with the file's values laid over it. The text is an
// object; every key in it is optional, and an object given for a section
// replaces only the keys it contains, so `{"server":{"port":9000}}` changes the
// port and nothing else. Arrays and scalars replace what they are given for.
//
// A "$schema" key at the top is allowed and ignored: that is how editors are
// pointed at the schema (docs/config/).
LoadResult load_config(const std::string& text);

// The same, with the profile named by whoever runs the program (a command line option)
// instead of by the file: `profile_override`, if it is not empty, wins over the file's
// "profile" key and over the default.
LoadResult load_config(const std::string& text, const std::string& profile_override);

// A profile as it is, with no overrides.
LoadResult load_profile(const std::string& name);

// What is wrong with a Config that was built by hand rather than loaded: the
// ranges of every field and the constraints between them. load_config() applies
// this to what it builds.
std::vector<Diagnostic> validate(const Config& config);

// The configuration as JSON: keys in alphabetical order, two-space indent, a
// newline at the end. The same Config always gives the same bytes, so this is
// what tests compare and what a command that prints the effective configuration
// shows; load_config(to_json(c)) gives c back.
std::string to_json(const Config& config);

}  // namespace config
}  // namespace webhmi

#endif  // WEBHMI_CONFIG_CONFIG_H
