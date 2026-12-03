// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The sessions of the logged-in users (docs/adr/0008). A token is 32 random bytes in base64url;
// the table keeps only its SHA-256, so what is in memory is not a token anybody can use. A session
// ends after `idle_s` without use and `max_s` after the login, on a monotonic clock (a board's
// wall clock jumps when it learns the time). The table is bounded: when it is full the session
// used least recently goes, so that a login is never refused for lack of room.
#ifndef WEBHMI_SECURITY_SESSION_H
#define WEBHMI_SECURITY_SESSION_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

#include "webhmi/security/role.h"
#include "webhmi/security/sha256.h"

namespace webhmi {
namespace security {

// Milliseconds on a monotonic clock. Replaceable, so that tests control time.
using MonotonicMs = std::function<std::uint64_t()>;
std::uint64_t steady_now_ms();

constexpr std::size_t kTokenChars = 43;  // 32 bytes in base64url, without padding

struct SessionConfig {
    std::uint32_t idle_s       = 900;
    std::uint32_t max_s        = 28800;
    std::uint32_t max_sessions = 8;
};

struct SessionInfo {
    std::uint64_t id = 0;  // never reused in the life of the process; 0 is no session
    std::string user;
    Role role = Role::kViewer;
};

struct SessionCounters {
    std::uint64_t created = 0;
    std::uint64_t expired = 0;
    std::uint64_t evicted = 0;  // pushed out by a full table
    std::uint64_t revoked = 0;  // logged out
};

// Thread-safe.
class SessionStore {
public:
    explicit SessionStore(const SessionConfig& config, MonotonicMs clock = steady_now_ms);

    // Makes a session. `*token` is what the client keeps. False only if there are no random bytes.
    bool create(std::string_view user, Role role, std::string* token, SessionInfo* info);

    // The session `token` names, if it is alive; it counts as use.
    bool validate(std::string_view token, SessionInfo* info);

    // Whether a session is alive, without counting as use (what a WebSocket asks every second).
    bool alive(std::uint64_t id);
    // Counts as use. False if the session is gone.
    bool touch(std::uint64_t id);
    bool revoke(std::uint64_t id);

    std::size_t size() const;
    SessionCounters counters() const;
    const SessionConfig& config() const { return config_; }

private:
    struct Entry {
        Sha256Digest key{};
        SessionInfo info;
        std::uint64_t created_ms = 0;
        std::uint64_t last_ms    = 0;
    };
    bool expired(const Entry& entry, std::uint64_t now) const;
    void purge_locked(std::uint64_t now);  // drops the sessions that are over

    const SessionConfig config_;
    const MonotonicMs clock_;
    mutable std::mutex mutex_;
    std::map<std::uint64_t, Entry> by_id_;
    std::map<Sha256Digest, std::uint64_t> by_key_;
    std::uint64_t next_id_ = 1;
    SessionCounters counters_;
};

}  // namespace security
}  // namespace webhmi

#endif  // WEBHMI_SECURITY_SESSION_H
