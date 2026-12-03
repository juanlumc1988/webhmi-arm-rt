// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/config/profiles.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

namespace webhmi {
namespace config {

namespace {

struct Profile {
    const char* name;
    const char* json;
};

// Every field is given in every profile: a profile is complete on its own, and a
// field forgotten in one is a load error (tested), not a default taken from
// somewhere else.
constexpr Profile kProfiles[] = {
    {"dedicated", R"({
  "server": {
    "listen": "127.0.0.1",
    "port": 8080,
    "threads": 4,
    "max_connections": 64,
    "max_body_bytes": 262144,
    "read_timeout_ms": 5000,
    "write_timeout_ms": 5000,
    "idle_timeout_ms": 10000,
    "allowed_hosts": [],
    "trust_forwarded_for": false
  },
  "bridge": { "region": "/webhmi", "stale_after_ms": 1000 },
  "frontend": { "static_dir": "" },
  "auth": {
    "mode": "none",
    "credentials_file": "",
    "anonymous_role": "viewer",
    "session_idle_s": 900,
    "session_max_s": 28800,
    "max_sessions": 8,
    "cookie_secure": true,
    "allowed_origins": []
  },
  "audit": {
    "path": "",
    "requests": "changes",
    "max_bytes": 1048576,
    "keep": 4,
    "queue_entries": 1024
  },
  "telemetry": { "rate_hz": 50, "max_websockets": 16, "slow_client": "drop", "slow_client_ms": 5000 },
  "resources": {
    "cpu_affinity": [],
    "scheduler": "other",
    "nice": 0,
    "memory_limit_bytes": 0
  },
  "log": { "level": "info" }
})"},
    {"minimal", R"({
  "server": {
    "listen": "127.0.0.1",
    "port": 8080,
    "threads": 1,
    "max_connections": 4,
    "max_body_bytes": 16384,
    "read_timeout_ms": 3000,
    "write_timeout_ms": 3000,
    "idle_timeout_ms": 2000,
    "allowed_hosts": [],
    "trust_forwarded_for": false
  },
  "bridge": { "region": "/webhmi", "stale_after_ms": 1000 },
  "frontend": { "static_dir": "" },
  "auth": {
    "mode": "none",
    "credentials_file": "",
    "anonymous_role": "viewer",
    "session_idle_s": 900,
    "session_max_s": 28800,
    "max_sessions": 2,
    "cookie_secure": true,
    "allowed_origins": []
  },
  "audit": {
    "path": "",
    "requests": "changes",
    "max_bytes": 262144,
    "keep": 2,
    "queue_entries": 256
  },
  "telemetry": { "rate_hz": 2, "max_websockets": 1, "slow_client": "disconnect", "slow_client_ms": 3000 },
  "resources": {
    "cpu_affinity": [],
    "scheduler": "batch",
    "nice": 19,
    "memory_limit_bytes": 0
  },
  "log": { "level": "warn" }
})"},
    {"shared", R"({
  "server": {
    "listen": "127.0.0.1",
    "port": 8080,
    "threads": 2,
    "max_connections": 16,
    "max_body_bytes": 65536,
    "read_timeout_ms": 5000,
    "write_timeout_ms": 5000,
    "idle_timeout_ms": 5000,
    "allowed_hosts": [],
    "trust_forwarded_for": false
  },
  "bridge": { "region": "/webhmi", "stale_after_ms": 1000 },
  "frontend": { "static_dir": "" },
  "auth": {
    "mode": "none",
    "credentials_file": "",
    "anonymous_role": "viewer",
    "session_idle_s": 900,
    "session_max_s": 28800,
    "max_sessions": 4,
    "cookie_secure": true,
    "allowed_origins": []
  },
  "audit": {
    "path": "",
    "requests": "changes",
    "max_bytes": 524288,
    "keep": 3,
    "queue_entries": 512
  },
  "telemetry": { "rate_hz": 10, "max_websockets": 4, "slow_client": "disconnect", "slow_client_ms": 5000 },
  "resources": {
    "cpu_affinity": [],
    "scheduler": "other",
    "nice": 10,
    "memory_limit_bytes": 0
  },
  "log": { "level": "info" }
})"},
};

}  // namespace

std::vector<std::string> profile_names() {
    std::vector<std::string> names;
    for (const Profile& p : kProfiles) {
        names.emplace_back(p.name);
    }
    return names;
}

bool profile_json(const std::string& name, std::string* out) {
    const auto* const found = std::find_if(std::begin(kProfiles), std::end(kProfiles),
                                           [&](const Profile& p) { return name == p.name; });
    if (found == std::end(kProfiles)) {
        return false;
    }
    if (out != nullptr) {
        *out = found->json;
    }
    return true;
}

}  // namespace config
}  // namespace webhmi
