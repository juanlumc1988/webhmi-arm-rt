// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/security/session.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "webhmi/security/random.h"
#include "webhmi/security/role.h"
#include "webhmi/security/sha256.h"

namespace webhmi {
namespace security {

std::uint64_t steady_now_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

SessionStore::SessionStore(const SessionConfig& config, MonotonicMs clock)
    : config_(config), clock_(clock ? std::move(clock) : MonotonicMs(steady_now_ms)) {}

bool SessionStore::expired(const Entry& entry, std::uint64_t now) const {
    return now - entry.last_ms >= std::uint64_t{config_.idle_s} * 1000U ||
           now - entry.created_ms >= std::uint64_t{config_.max_s} * 1000U;
}

void SessionStore::purge_locked(std::uint64_t now) {
    for (auto it = by_id_.begin(); it != by_id_.end();) {
        if (expired(it->second, now)) {
            by_key_.erase(it->second.key);
            it = by_id_.erase(it);
            ++counters_.expired;
        } else {
            ++it;
        }
    }
}

bool SessionStore::create(std::string_view user, Role role, std::string* token, SessionInfo* info) {
    std::array<std::uint8_t, 32> raw{};
    if (!random_bytes(raw.data(), raw.size())) {
        return false;
    }
    std::string text = base64_encode(raw.data(), raw.size(), true);
    Entry entry;
    entry.key = sha256(text);
    secure_zero(raw.data(), raw.size());

    const std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t now = clock_();
    purge_locked(now);
    while (!by_id_.empty() && by_id_.size() >= config_.max_sessions) {
        auto least = by_id_.begin();
        for (auto it = by_id_.begin(); it != by_id_.end(); ++it) {
            if (it->second.last_ms < least->second.last_ms) {
                least = it;
            }
        }
        by_key_.erase(least->second.key);
        by_id_.erase(least);
        ++counters_.evicted;
    }
    entry.info.id         = next_id_++;
    entry.info.user       = std::string(user);
    entry.info.role       = role;
    entry.created_ms      = now;
    entry.last_ms         = now;
    by_key_[entry.key]    = entry.info.id;
    *info                 = entry.info;
    by_id_[entry.info.id] = std::move(entry);
    ++counters_.created;
    *token = std::move(text);
    return true;
}

bool SessionStore::validate(std::string_view token, SessionInfo* info) {
    if (token.size() != kTokenChars) {
        return false;
    }
    const Sha256Digest key = sha256(token);
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto by_key = by_key_.find(key);
    if (by_key == by_key_.end()) {
        return false;
    }
    const auto it           = by_id_.find(by_key->second);
    const std::uint64_t now = clock_();
    if (it == by_id_.end() || expired(it->second, now)) {
        if (it != by_id_.end()) {
            by_id_.erase(it);
            ++counters_.expired;
        }
        by_key_.erase(by_key);
        return false;
    }
    it->second.last_ms = now;
    *info              = it->second.info;
    return true;
}

bool SessionStore::alive(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = by_id_.find(id);
    if (it == by_id_.end()) {
        return false;
    }
    if (expired(it->second, clock_())) {
        by_key_.erase(it->second.key);
        by_id_.erase(it);
        ++counters_.expired;
        return false;
    }
    return true;
}

bool SessionStore::touch(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = by_id_.find(id);
    if (it == by_id_.end()) {
        return false;
    }
    const std::uint64_t now = clock_();
    if (expired(it->second, now)) {
        by_key_.erase(it->second.key);
        by_id_.erase(it);
        ++counters_.expired;
        return false;
    }
    it->second.last_ms = now;
    return true;
}

bool SessionStore::revoke(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = by_id_.find(id);
    if (it == by_id_.end()) {
        return false;
    }
    by_key_.erase(it->second.key);
    by_id_.erase(it);
    ++counters_.revoked;
    return true;
}

std::size_t SessionStore::size() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return by_id_.size();
}

SessionCounters SessionStore::counters() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return counters_;
}

}  // namespace security
}  // namespace webhmi
