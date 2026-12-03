// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/security/login.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "webhmi/security/credentials.h"
#include "webhmi/security/password.h"
#include "webhmi/security/session.h"

namespace webhmi {
namespace security {

LoginThrottle::LoginThrottle(const ThrottleConfig& config, MonotonicMs clock)
    : config_(config), clock_(clock ? std::move(clock) : MonotonicMs(steady_now_ms)) {}

void LoginThrottle::purge_locked(std::uint64_t now) {
    const std::uint64_t forget = std::uint64_t{config_.forget_s} * 1000U;
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (now - it->second.last_ms >= forget) {
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
}

std::uint32_t LoginThrottle::blocked_for_s(std::string_view key) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(key);
    if (it == entries_.end()) {
        return 0;
    }
    const std::uint64_t now = clock_();
    if (it->second.blocked_until_ms <= now) {
        return 0;
    }
    return static_cast<std::uint32_t>((it->second.blocked_until_ms - now + 999U) / 1000U);
}

void LoginThrottle::failure(std::string_view key) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t now = clock_();
    purge_locked(now);
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        while (entries_.size() >= config_.max_keys && !entries_.empty()) {
            auto least = entries_.begin();
            for (auto e = entries_.begin(); e != entries_.end(); ++e) {
                if (e->second.last_ms < least->second.last_ms) {
                    least = e;
                }
            }
            entries_.erase(least);
        }
        it = entries_.emplace(std::string(key), Entry()).first;
    }
    Entry& entry = it->second;
    ++entry.failures;
    entry.last_ms = now;
    if (entry.failures >= config_.free_failures) {
        const std::uint32_t shift =
            std::min<std::uint32_t>(entry.failures - config_.free_failures, 16);
        const std::uint64_t block =
            std::min<std::uint64_t>(std::uint64_t{1} << shift, config_.max_block_s);
        entry.blocked_until_ms = now + block * 1000U;
    }
}

void LoginThrottle::success(std::string_view key) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(key);
    if (it != entries_.end()) {
        entries_.erase(it);
    }
}

std::size_t LoginThrottle::keys() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

LoginService::LoginService(Credentials credentials, SessionStore* sessions, LoginThrottle* throttle,
                           Verify verify)
    : credentials_(std::move(credentials)), sessions_(sessions), throttle_(throttle),
      verify_(std::move(verify)) {
    // The filler is the hash of the user with the most iterations, so that "no such user" costs
    // what the slowest real one does.
    if (const Credential* costliest = credentials_.costliest(); costliest != nullptr) {
        filler_ = costliest->hash;
    }
}

LoginResult LoginService::login(std::string_view user, std::string_view password,
                                std::string_view client) {
    LoginResult result;
    const auto count = [&](std::uint64_t LoginCounters::*field) {
        const std::lock_guard<std::mutex> lock(counters_mutex_);
        ++(counters_.*field);
    };
    if (const std::uint32_t wait = throttle_->blocked_for_s(client); wait > 0) {
        count(&LoginCounters::throttled);
        result.outcome       = LoginResult::Outcome::kThrottled;
        result.retry_after_s = wait;
        return result;
    }
    if (user.size() > kMaxUserName || password.empty() || password.size() > kMaxPasswordBytes) {
        throttle_->failure(client);
        count(&LoginCounters::failed);
        return result;  // kBadCredentials, with no work done
    }
    std::unique_lock<std::mutex> slot(verifying_, std::try_to_lock);
    if (!slot.owns_lock()) {
        count(&LoginCounters::busy);
        result.outcome       = LoginResult::Outcome::kBusy;
        result.retry_after_s = 1;
        return result;
    }
    const Credential* known = credentials_.find(user);
    const bool right        = verify_(password, known != nullptr ? known->hash : filler_);
    slot.unlock();
    if (known == nullptr || !right) {
        throttle_->failure(client);
        count(&LoginCounters::failed);
        return result;
    }
    if (!sessions_->create(user, known->role, &result.token, &result.session)) {
        result.outcome = LoginResult::Outcome::kUnavailable;
        return result;
    }
    throttle_->success(client);
    count(&LoginCounters::ok);
    result.outcome = LoginResult::Outcome::kOk;
    return result;
}

LoginCounters LoginService::counters() const {
    const std::lock_guard<std::mutex> lock(counters_mutex_);
    return counters_;
}

}  // namespace security
}  // namespace webhmi
