// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/config/config.h"

#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "strict_json.h"
#include "webhmi/bridge/shm_region.h"
#include "webhmi/config/profiles.h"
#include "webhmi/net/address.h"

namespace webhmi {
namespace config {

namespace {

using nlohmann::json;

constexpr std::uint32_t kMaxBodyLimit = 16U * 1024U * 1024U;
// What a memory limit has to leave room for. The limit is on the data of the process, which
// counts the stack of every thread (kThreadStackBytes of address space each, which the daemon
// sets for its threads itself) and not only the heap: measured on the daemon with stacks of 8 MiB,
// 24 MiB makes it fail to create its threads and 32 MiB runs it, with two serving threads. So the
// floor is the stacks of the serving threads, one for each WebSocket connection admitted, the
// listening one, the telemetry pump and the main one (which is counted although the stack of the
// main thread is not data, as room), and room for the heap.
constexpr std::uint64_t kHeapAllowance = std::uint64_t{8} * 1024 * 1024;
constexpr std::uint64_t kThreadsBesidesServing =
    3;  // the one that listens, the pump and the main one
constexpr std::uint64_t kMaxMemoryLimit = std::uint64_t{64} * 1024 * 1024 * 1024;
constexpr std::size_t kMaxCpus          = 1024;

std::string join(const std::string& parent, const std::string& key) {
    return parent.empty() ? key : parent + "." + key;
}

std::string joined_names(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& n : names) {
        out += (out.empty() ? "" : ", ") + n;
    }
    return out;
}

// ---- JSON to Config: types and keys ---------------------------------------------------

// Reads the members of one JSON object, noting which were asked for, so that
// whatever is left over can be reported as unknown. Every member asked for is
// required: a profile gives them all.
class ObjectReader {
public:
    ObjectReader(const json& value, std::string path, std::vector<Diagnostic>* problems)
        : value_(value), path_(std::move(path)), problems_(problems) {
        if (!value.is_object()) {
            problems_->push_back({path_, "must be an object"});
            usable_ = false;
        }
    }

    const json* member(const std::string& key) {
        if (!usable_) {
            return nullptr;
        }
        asked_.insert(key);
        const auto it = value_.find(key);
        if (it == value_.end()) {
            problems_->push_back({join(path_, key), "is missing"});
            return nullptr;
        }
        return &*it;
    }

    bool read_string(const std::string& key, std::string* out) {
        const json* v = member(key);
        if (v == nullptr) {
            return false;
        }
        if (!v->is_string()) {
            problems_->push_back({join(path_, key), "must be a string"});
            return false;
        }
        *out = v->get<std::string>();
        return true;
    }

    // A whole number that fits T. (Whether it is in the range the setting allows
    // is validate()'s: a number too big for the type is not a number at all.)
    template <typename T> bool read_number(const std::string& key, T* out) {
        const json* v = member(key);
        if (v == nullptr) {
            return false;
        }
        std::uint64_t value = 0;
        if (!as_number(*v, std::numeric_limits<T>::max(), &value)) {
            problems_->push_back(
                {join(path_, key), "must be a whole number from 0 to " +
                                       std::to_string(std::numeric_limits<T>::max())});
            return false;
        }
        *out = static_cast<T>(value);
        return true;
    }

    bool read_bool(const std::string& key, bool* out) {
        const json* v = member(key);
        if (v == nullptr) {
            return false;
        }
        if (!v->is_boolean()) {
            problems_->push_back({join(path_, key), "must be true or false"});
            return false;
        }
        *out = v->get<bool>();
        return true;
    }

    // An array of strings; `out` is replaced.
    bool read_strings(const std::string& key, std::vector<std::string>* out) {
        const json* v = member(key);
        if (v == nullptr) {
            return false;
        }
        if (!v->is_array()) {
            problems_->push_back({join(path_, key), "must be an array of strings"});
            return false;
        }
        std::vector<std::string> items;
        for (std::size_t i = 0; i < v->size(); ++i) {
            if (!(*v)[i].is_string()) {
                problems_->push_back(
                    {join(path_, key) + "[" + std::to_string(i) + "]", "must be a string"});
                return false;
            }
            items.push_back((*v)[i].get<std::string>());
        }
        *out = std::move(items);
        return true;
    }

    // Reports every member nobody asked for.
    void finish() {
        if (!usable_) {
            return;
        }
        for (auto it = value_.begin(); it != value_.end(); ++it) {
            if (asked_.count(it.key()) == 0) {
                const std::vector<std::string> known(asked_.begin(), asked_.end());
                problems_->push_back({join(path_, it.key()),
                                      "is not a known key (here: " + joined_names(known) + ")"});
            }
        }
    }

    static bool as_number(const json& v, std::uint64_t max, std::uint64_t* out) {
        if (!v.is_number_unsigned()) {
            return false;
        }
        const auto n = v.get<std::uint64_t>();
        if (n > max) {
            return false;
        }
        *out = n;
        return true;
    }

private:
    const json& value_;
    std::string path_;
    std::vector<Diagnostic>* problems_;
    std::set<std::string> asked_;
    bool usable_ = true;
};

constexpr SchedulerPolicy kSchedulers[]    = {SchedulerPolicy::kOther, SchedulerPolicy::kBatch,
                                              SchedulerPolicy::kIdle};
constexpr LogLevel kLevels[]               = {LogLevel::kError, LogLevel::kWarn, LogLevel::kInfo,
                                              LogLevel::kDebug};
constexpr SlowClientPolicy kSlowPolicies[] = {SlowClientPolicy::kDrop,
                                              SlowClientPolicy::kDisconnect};
constexpr AuditRequests kAuditRequests[]   = {AuditRequests::kChanges, AuditRequests::kAll};

// The one in `all` whose name is `text`.
template <typename Enum, std::size_t N>
bool parse_name(const Enum (&all)[N], const std::string& text, Enum* out) {
    const auto* const found =
        std::find_if(std::begin(all), std::end(all), [&](Enum e) { return text == to_string(e); });
    if (found == std::end(all)) {
        return false;
    }
    *out = *found;
    return true;
}

bool parse_scheduler(const std::string& text, SchedulerPolicy* out) {
    return parse_name(kSchedulers, text, out);
}

bool parse_level(const std::string& text, LogLevel* out) {
    return parse_name(kLevels, text, out);
}

bool parse_slow_policy(const std::string& text, SlowClientPolicy* out) {
    return parse_name(kSlowPolicies, text, out);
}

bool parse_audit_requests(const std::string& text, AuditRequests* out) {
    return parse_name(kAuditRequests, text, out);
}

void read_server(const json& v, ServerSettings* s, std::vector<Diagnostic>* problems) {
    ObjectReader r(v, "server", problems);
    r.read_string("listen", &s->listen);
    r.read_number("port", &s->port);
    r.read_number("threads", &s->threads);
    r.read_number("max_connections", &s->max_connections);
    r.read_number("max_body_bytes", &s->max_body_bytes);
    r.read_number("read_timeout_ms", &s->read_timeout_ms);
    r.read_number("write_timeout_ms", &s->write_timeout_ms);
    r.read_number("idle_timeout_ms", &s->idle_timeout_ms);
    r.read_strings("allowed_hosts", &s->allowed_hosts);
    r.read_bool("trust_forwarded_for", &s->trust_forwarded_for);
    r.finish();
}

void read_resources(const json& v, ResourceSettings* s, std::vector<Diagnostic>* problems) {
    ObjectReader r(v, "resources", problems);
    r.read_number("nice", &s->nice);
    r.read_number("memory_limit_bytes", &s->memory_limit_bytes);

    std::string scheduler;
    if (r.read_string("scheduler", &scheduler) && !parse_scheduler(scheduler, &s->scheduler)) {
        problems->push_back({"resources.scheduler",
                             "must be one of: other, batch, idle (real-time policies are not "
                             "offered to the web side)"});
    }

    if (const json* cpus = r.member("cpu_affinity")) {
        if (!cpus->is_array()) {
            problems->push_back({"resources.cpu_affinity", "must be an array of CPU numbers"});
        } else {
            s->cpu_affinity.clear();
            for (std::size_t i = 0; i < cpus->size(); ++i) {
                std::uint64_t cpu = 0;
                if (ObjectReader::as_number((*cpus)[i], std::numeric_limits<std::uint32_t>::max(),
                                            &cpu)) {
                    s->cpu_affinity.push_back(static_cast<std::uint32_t>(cpu));
                } else {
                    problems->push_back({"resources.cpu_affinity[" + std::to_string(i) + "]",
                                         "must be a CPU number (a whole number from 0)"});
                }
            }
        }
    }
    r.finish();
}

// Reads a whole document into a Config. Every problem found is added; the Config
// is only to be used if there are none.
Config read_config(const json& doc, const std::string& profile, std::vector<Diagnostic>* problems) {
    Config c;
    c.profile = profile;
    ObjectReader top(doc, "", problems);

    if (const json* v = top.member("server")) {
        read_server(*v, &c.server, problems);
    }
    if (const json* v = top.member("bridge")) {
        ObjectReader r(*v, "bridge", problems);
        r.read_string("region", &c.bridge.region);
        r.read_number("stale_after_ms", &c.bridge.stale_after_ms);
        r.finish();
    }
    if (const json* v = top.member("frontend")) {
        ObjectReader r(*v, "frontend", problems);
        r.read_string("static_dir", &c.frontend.static_dir);
        r.finish();
    }
    if (const json* v = top.member("auth")) {
        ObjectReader r(*v, "auth", problems);
        r.read_string("mode", &c.auth.mode);
        r.read_string("credentials_file", &c.auth.credentials_file);
        r.read_string("anonymous_role", &c.auth.anonymous_role);
        r.read_number("session_idle_s", &c.auth.session_idle_s);
        r.read_number("session_max_s", &c.auth.session_max_s);
        r.read_number("max_sessions", &c.auth.max_sessions);
        r.read_bool("cookie_secure", &c.auth.cookie_secure);
        r.read_strings("allowed_origins", &c.auth.allowed_origins);
        r.finish();
    }
    if (const json* v = top.member("audit")) {
        ObjectReader r(*v, "audit", problems);
        r.read_string("path", &c.audit.path);
        std::string requests;
        if (r.read_string("requests", &requests) &&
            !parse_audit_requests(requests, &c.audit.requests)) {
            problems->push_back({"audit.requests", "must be one of: changes, all"});
        }
        r.read_number("max_bytes", &c.audit.max_bytes);
        r.read_number("keep", &c.audit.keep);
        r.read_number("queue_entries", &c.audit.queue_entries);
        r.finish();
    }
    if (const json* v = top.member("telemetry")) {
        ObjectReader r(*v, "telemetry", problems);
        r.read_number("rate_hz", &c.telemetry.rate_hz);
        r.read_number("max_websockets", &c.telemetry.max_websockets);
        r.read_number("slow_client_ms", &c.telemetry.slow_client_ms);
        std::string slow;
        if (r.read_string("slow_client", &slow) &&
            !parse_slow_policy(slow, &c.telemetry.slow_client)) {
            problems->push_back({"telemetry.slow_client", "must be one of: drop, disconnect"});
        }
        r.finish();
    }
    if (const json* v = top.member("resources")) {
        read_resources(*v, &c.resources, problems);
    }
    if (const json* v = top.member("log")) {
        ObjectReader r(*v, "log", problems);
        std::string level;
        if (r.read_string("level", &level) && !parse_level(level, &c.log.level)) {
            problems->push_back({"log.level", "must be one of: error, warn, info, debug"});
        }
        r.finish();
    }
    top.finish();
    return c;
}

// ---- validation: ranges and constraints between settings ---------------------------------

class Checker {
public:
    explicit Checker(std::vector<Diagnostic>* problems) : problems_(problems) {}

    void range(const std::string& path, std::uint64_t value, std::uint64_t low,
               std::uint64_t high) {
        if (value < low || value > high) {
            problems_->push_back({path, "must be from " + std::to_string(low) + " to " +
                                            std::to_string(high) + ", not " +
                                            std::to_string(value)});
        }
    }
    void fail(const std::string& path, const std::string& message) {
        problems_->push_back({path, message});
    }

private:
    std::vector<Diagnostic>* problems_;
};

bool is_mode_name(const std::string& s) {
    return !s.empty() && s.size() <= 32 && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

// An origin as a browser sends it, which is how it is compared: lower case, the port only when it
// is not the default of the scheme, and nothing after the host. One that is written another way
// could never match, and a setting that never matches is a mistake to refuse, not to ignore.
bool is_lower_dns_name(const std::string& host) {
    const auto name = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
    };
    return !host.empty() && std::all_of(host.begin(), host.end(), name) && host.front() != '.' &&
           host.front() != '-' && host.back() != '.' && host.back() != '-' &&
           host.find("..") == std::string::npos;
}

// "[::1]" or "[::1]:8443" into its host and its port (empty if there is none).
bool split_bracketed(const std::string& rest, std::string* host, std::string* port) {
    const std::size_t close = rest.find(']');
    if (close == std::string::npos) {
        return false;
    }
    *host = rest.substr(1, close - 1);
    if (close + 1 < rest.size()) {
        if (rest[close + 1] != ':') {
            return false;
        }
        *port = rest.substr(close + 2);
        if (port->empty()) {
            return false;
        }
    }
    const auto hex = [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == ':' || c == '.';
    };
    return host->find(':') != std::string::npos && std::all_of(host->begin(), host->end(), hex);
}

// "name" or "name:8443" into its host and its port (empty if there is none).
bool split_named(const std::string& rest, std::string* host, std::string* port) {
    *host                   = rest;
    const std::size_t colon = rest.find(':');
    if (colon != std::string::npos) {
        *host = rest.substr(0, colon);
        *port = rest.substr(colon + 1);
        if (port->empty()) {
            return false;
        }
    }
    return is_lower_dns_name(*host);
}

// A port that was written because it is not the one the scheme has.
bool is_explicit_port(const std::string& port, int default_port) {
    if (port.size() > 5 || port[0] == '0' ||
        !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return false;
    }
    const int number = std::stoi(port);
    return number >= 1 && number <= 65535 && number != default_port;
}

bool is_origin(const std::string& s) {
    std::string rest;
    int default_port = 0;
    if (s.compare(0, 7, "http://") == 0) {
        rest         = s.substr(7);
        default_port = 80;
    } else if (s.compare(0, 8, "https://") == 0) {
        rest         = s.substr(8);
        default_port = 443;
    } else {
        return false;
    }
    if (rest.empty() || rest.size() > 255) {
        return false;
    }
    std::string host;
    std::string port;
    const bool shaped =
        rest[0] == '[' ? split_bracketed(rest, &host, &port) : split_named(rest, &host, &port);
    return shaped && (port.empty() || is_explicit_port(port, default_port));
}

// A name that a Host can have: lower case letters, digits, '-' and '.', or an IP literal (an IPv6
// one without brackets). Compared in lower case, so one that is not is a setting that never
// matches.
bool is_host_name(const std::string& s) {
    if (s.empty() || s.size() > 253) {
        return false;
    }
    if (net::is_ip_literal(s)) {
        // IPv6 in capitals would not match what is compared.
        return std::none_of(s.begin(), s.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
    }
    return is_lower_dns_name(s);
}

// What decides whom the server answers: the names it is for, and the one rule that keeps it from
// being exposed with nobody asking who comes (docs/adr/0008, section 5).
void validate_hosts(const ServerSettings& s, const AuthSettings& a, Checker* check) {
    if (s.allowed_hosts.size() > 16) {
        check->fail("server.allowed_hosts", "has more than 16 names");
    }
    for (std::size_t i = 0; i < s.allowed_hosts.size(); ++i) {
        if (!is_host_name(s.allowed_hosts[i])) {
            check->fail("server.allowed_hosts[" + std::to_string(i) + "]",
                        "must be a host name in lower case, or an IP address, without a port");
        }
    }
    const bool loopback = net::is_loopback_name(s.listen);
    if (!loopback && s.allowed_hosts.empty()) {
        check->fail("server.allowed_hosts",
                    "is needed when server.listen is not the loopback: the names the clients use "
                    "to reach this server");
    }
    if (!loopback && a.mode == "none") {
        check->fail("auth.mode",
                    "none is only for a server that listens on the loopback: use password, or "
                    "server.listen 127.0.0.1 behind a proxy that asks who comes");
    }
}

void validate_auth(const AuthSettings& a, Checker* check) {
    if (a.credentials_file.size() > 4096 || a.credentials_file.find('\0') != std::string::npos) {
        check->fail("auth.credentials_file", "must be a path of at most 4096 characters");
    }
    if (a.mode == "password" && a.credentials_file.empty()) {
        check->fail("auth.credentials_file", "is needed with auth.mode password");
    }
    if (a.mode != "password" && !a.credentials_file.empty()) {
        check->fail("auth.credentials_file", "is only used with auth.mode password");
    }
    if (a.anonymous_role != "viewer" && a.anonymous_role != "operator") {
        check->fail("auth.anonymous_role", "must be one of: viewer, operator");
    } else if (a.mode == "password" && a.anonymous_role != "viewer") {
        check->fail("auth.anonymous_role",
                    "is for auth.mode none; with password nobody is anonymous");
    }
    check->range("auth.session_idle_s", a.session_idle_s, 10, 86400);
    check->range("auth.session_max_s", a.session_max_s, 60, 604800);
    check->range("auth.max_sessions", a.max_sessions, 1, 64);
    if (a.session_idle_s > a.session_max_s) {
        check->fail("auth.session_idle_s",
                    "must not exceed auth.session_max_s (" + std::to_string(a.session_max_s) + ")");
    }
    if (a.allowed_origins.size() > 16) {
        check->fail("auth.allowed_origins", "has more than 16 origins");
    }
    for (std::size_t i = 0; i < a.allowed_origins.size(); ++i) {
        if (!is_origin(a.allowed_origins[i])) {
            check->fail("auth.allowed_origins[" + std::to_string(i) + "]",
                        "must be an origin: http:// or https:// and a host, without a path");
        }
    }
}

void validate_audit(const AuditSettings& a, Checker* check) {
    if (a.path.size() > 4096 || a.path.find('\0') != std::string::npos) {
        check->fail("audit.path", "must be a path of at most 4096 characters");
    } else if (!a.path.empty() && (a.path.front() != '/' || a.path.back() == '/')) {
        check->fail("audit.path", "must be an absolute path to a file, or empty for no record");
    }
    check->range("audit.max_bytes", a.max_bytes, 4096, std::uint64_t{1} << 30);
    check->range("audit.keep", a.keep, 1, 16);
    check->range("audit.queue_entries", a.queue_entries, 16, 65536);
}

void sort_problems(std::vector<Diagnostic>* problems) {
    std::sort(problems->begin(), problems->end(), [](const Diagnostic& a, const Diagnostic& b) {
        return a.path != b.path ? a.path < b.path : a.message < b.message;
    });
}

}  // namespace

const char* to_string(SchedulerPolicy policy) {
    switch (policy) {
    case SchedulerPolicy::kOther:
        return "other";
    case SchedulerPolicy::kBatch:
        return "batch";
    case SchedulerPolicy::kIdle:
        return "idle";
    }
    return "other";
}

const char* to_string(SlowClientPolicy policy) {
    switch (policy) {
    case SlowClientPolicy::kDrop:
        return "drop";
    case SlowClientPolicy::kDisconnect:
        return "disconnect";
    }
    return "drop";
}

const char* to_string(AuditRequests requests) {
    switch (requests) {
    case AuditRequests::kChanges:
        return "changes";
    case AuditRequests::kAll:
        return "all";
    }
    return "changes";
}

const char* to_string(LogLevel level) {
    switch (level) {
    case LogLevel::kError:
        return "error";
    case LogLevel::kWarn:
        return "warn";
    case LogLevel::kInfo:
        return "info";
    case LogLevel::kDebug:
        return "debug";
    }
    return "info";
}

std::string format(const Diagnostic& diagnostic) {
    return diagnostic.path.empty() ? diagnostic.message
                                   : diagnostic.path + ": " + diagnostic.message;
}

std::vector<Diagnostic> validate(const Config& c) {
    std::vector<Diagnostic> problems;
    Checker check(&problems);

    if (c.server.listen.empty() || c.server.listen.size() > 255 ||
        c.server.listen.find('\0') != std::string::npos) {
        check.fail("server.listen", "must be an address or a name of 1 to 255 characters");
    }
    check.range("server.threads", c.server.threads, 1, 64);
    check.range("server.max_connections", c.server.max_connections, 1, 1024);
    check.range("server.max_body_bytes", c.server.max_body_bytes, 0, kMaxBodyLimit);
    check.range("server.read_timeout_ms", c.server.read_timeout_ms, 1, 600000);
    check.range("server.write_timeout_ms", c.server.write_timeout_ms, 1, 600000);
    check.range("server.idle_timeout_ms", c.server.idle_timeout_ms, 0, 600000);
    validate_hosts(c.server, c.auth, &check);

    if (!bridge::SharedRegion::valid_name(c.bridge.region.c_str()) ||
        c.bridge.region.find('\0') != std::string::npos) {
        check.fail("bridge.region",
                   "must be a region name: a '/', then up to 48 letters, digits, '.', '_' or '-'");
    }
    check.range("bridge.stale_after_ms", c.bridge.stale_after_ms, 1, 86400000);

    if (c.frontend.static_dir.size() > 4096 ||
        c.frontend.static_dir.find('\0') != std::string::npos) {
        check.fail("frontend.static_dir", "must be a path of at most 4096 characters");
    }
    if (!is_mode_name(c.auth.mode)) {
        check.fail("auth.mode", "must be a name of 1 to 32 lower-case letters, digits, '_' or '-'");
    }
    validate_auth(c.auth, &check);
    validate_audit(c.audit, &check);

    check.range("telemetry.rate_hz", c.telemetry.rate_hz, 0, 1000);
    check.range("telemetry.max_websockets", c.telemetry.max_websockets, 0, 1024);
    check.range("telemetry.slow_client_ms", c.telemetry.slow_client_ms, 100, 600000);

    if (c.resources.cpu_affinity.size() > kMaxCpus) {
        check.fail("resources.cpu_affinity", "has more than " + std::to_string(kMaxCpus) + " CPUs");
    }
    std::set<std::uint32_t> seen;
    for (std::size_t i = 0; i < c.resources.cpu_affinity.size(); ++i) {
        const std::uint32_t cpu = c.resources.cpu_affinity[i];
        const std::string path  = "resources.cpu_affinity[" + std::to_string(i) + "]";
        if (cpu >= kMaxCpus) {
            check.fail(path, "must be a CPU number below " + std::to_string(kMaxCpus));
        } else if (!seen.insert(cpu).second) {
            check.fail(path, "CPU " + std::to_string(cpu) + " is listed twice");
        }
    }
    // Never above normal priority: the web side must not take the CPU from the
    // real-time one, and a negative nice would.
    check.range("resources.nice", c.resources.nice, 0, 19);
    if (c.resources.memory_limit_bytes != 0) {
        const std::uint64_t floor = (std::uint64_t{c.server.threads} + c.telemetry.max_websockets +
                                     kThreadsBesidesServing) *
                                        kThreadStackBytes +
                                    kHeapAllowance;
        check.range("resources.memory_limit_bytes", c.resources.memory_limit_bytes, floor,
                    kMaxMemoryLimit);
    }

    // The constraints between settings.
    if (c.server.threads > c.server.max_connections) {
        check.fail("server.threads", "must not exceed server.max_connections (" +
                                         std::to_string(c.server.max_connections) + ")");
    }
    if (c.telemetry.max_websockets > c.server.max_connections) {
        check.fail("telemetry.max_websockets", "must not exceed server.max_connections (" +
                                                   std::to_string(c.server.max_connections) +
                                                   "): a WebSocket is a connection");
    }

    sort_problems(&problems);
    return problems;
}

LoadResult load_config(const std::string& text) {
    return load_config(text, std::string());
}

LoadResult load_config(const std::string& text, const std::string& profile_override) {
    LoadResult result;
    json doc;
    if (!parse_strict(text, &doc, &result.problems)) {
        sort_problems(&result.problems);
        return result;
    }
    if (!doc.is_object()) {
        result.problems.push_back({"", "the configuration must be a JSON object"});
        return result;
    }

    // The two keys that are not settings.
    std::string profile = kDefaultProfile;
    if (const auto it = doc.find("profile"); it != doc.end()) {
        if (!it->is_string()) {
            result.problems.push_back({"profile", "must be a string"});
            return result;
        }
        profile = it->get<std::string>();
        doc.erase("profile");
    }
    if (const auto it = doc.find("$schema"); it != doc.end()) {
        if (!it->is_string()) {
            result.problems.push_back({"$schema", "must be a string"});
            return result;
        }
        doc.erase("$schema");
    }

    if (!profile_override.empty()) {
        profile = profile_override;
    }
    std::string profile_text;
    if (!profile_json(profile, &profile_text)) {
        result.problems.push_back(
            {"profile", "there is no profile '" + profile +
                            "' (the profiles are: " + joined_names(profile_names()) + ")"});
        return result;
    }
    json merged;
    std::vector<Diagnostic> own_fault;
    if (!parse_strict(profile_text, &merged, &own_fault)) {
        // A profile that does not parse is a bug of this program, not of the
        // file; the tests make sure it cannot happen.
        result.problems.push_back({"profile", "the profile '" + profile + "' is itself invalid: " +
                                                  format(own_fault.front())});
        return result;
    }
    merge_into(&merged, doc);

    result.config = read_config(merged, profile, &result.problems);
    if (result.problems.empty()) {
        result.problems = validate(result.config);
    }
    sort_problems(&result.problems);
    return result;
}

LoadResult load_profile(const std::string& name) {
    json only       = json::object();
    only["profile"] = name;
    return load_config(only.dump());
}

std::string to_json(const Config& c) {
    json doc;
    doc["profile"] = c.profile;

    doc["server"]    = {{"listen", c.server.listen},
                        {"port", c.server.port},
                        {"threads", c.server.threads},
                        {"max_connections", c.server.max_connections},
                        {"max_body_bytes", c.server.max_body_bytes},
                        {"read_timeout_ms", c.server.read_timeout_ms},
                        {"write_timeout_ms", c.server.write_timeout_ms},
                        {"idle_timeout_ms", c.server.idle_timeout_ms},
                        {"allowed_hosts", c.server.allowed_hosts},
                        {"trust_forwarded_for", c.server.trust_forwarded_for}};
    doc["bridge"]    = {{"region", c.bridge.region}, {"stale_after_ms", c.bridge.stale_after_ms}};
    doc["frontend"]  = {{"static_dir", c.frontend.static_dir}};
    doc["auth"]      = {{"mode", c.auth.mode},
                        {"credentials_file", c.auth.credentials_file},
                        {"anonymous_role", c.auth.anonymous_role},
                        {"session_idle_s", c.auth.session_idle_s},
                        {"session_max_s", c.auth.session_max_s},
                        {"max_sessions", c.auth.max_sessions},
                        {"cookie_secure", c.auth.cookie_secure},
                        {"allowed_origins", c.auth.allowed_origins}};
    doc["audit"]     = {{"path", c.audit.path},
                        {"requests", to_string(c.audit.requests)},
                        {"max_bytes", c.audit.max_bytes},
                        {"keep", c.audit.keep},
                        {"queue_entries", c.audit.queue_entries}};
    doc["telemetry"] = {{"rate_hz", c.telemetry.rate_hz},
                        {"max_websockets", c.telemetry.max_websockets},
                        {"slow_client", to_string(c.telemetry.slow_client)},
                        {"slow_client_ms", c.telemetry.slow_client_ms}};
    doc["resources"] = {{"cpu_affinity", c.resources.cpu_affinity},
                        {"scheduler", to_string(c.resources.scheduler)},
                        {"nice", c.resources.nice},
                        {"memory_limit_bytes", c.resources.memory_limit_bytes}};
    doc["log"]       = {{"level", to_string(c.log.level)}};
    return doc.dump(2) + "\n";
}

}  // namespace config
}  // namespace webhmi
