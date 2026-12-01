// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// An IOsResources that changes nothing and writes down what it was asked, in order, so
// that what the daemon applies, and when, can be tested without affecting the process
// that tests it. A call can be made to fail, by name, to test what is done about it.

#ifndef WEBHMI_PLATFORM_FAKE_OS_RESOURCES_H
#define WEBHMI_PLATFORM_FAKE_OS_RESOURCES_H

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "webhmi/platform/os_resources.h"

namespace webhmi {
namespace platform {

class FakeOsResources final : public IOsResources {
public:
    Result set_cpu_affinity(const std::vector<std::uint32_t>& cpus) override {
        std::string text = "set_cpu_affinity(";
        for (std::size_t i = 0; i < cpus.size(); ++i) {
            text += (i == 0 ? "" : ",") + std::to_string(cpus[i]);
        }
        return record("set_cpu_affinity", text + ")");
    }
    Result set_scheduler(SchedulerPolicy policy) override {
        return record("set_scheduler", std::string("set_scheduler(") + to_string(policy) + ")");
    }
    Result set_nice(int nice) override {
        return record("set_nice", "set_nice(" + std::to_string(nice) + ")");
    }
    Result lock_memory(bool include_future) override {
        return record("lock_memory",
                      std::string("lock_memory(") + (include_future ? "future" : "current") + ")");
    }
    Result set_thread_stack(std::uint64_t bytes) override {
        return record("set_thread_stack", "set_thread_stack(" + std::to_string(bytes) + ")");
    }
    Result set_limit(Limit limit, std::uint64_t value) override {
        return record("set_limit", std::string("set_limit(") + to_string(limit) + "," +
                                       std::to_string(value) + ")");
    }

    // What was asked, in order, as "set_nice(10)".
    std::vector<std::string> calls() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }

    // Makes every later call of `name` ("set_nice") fail with `message`. The failed call
    // is still written down.
    void fail(const std::string& name, const std::string& message) {
        const std::lock_guard<std::mutex> lock(mutex_);
        failures_[name] = message;
    }

private:
    Result record(const std::string& name, const std::string& call) {
        const std::lock_guard<std::mutex> lock(mutex_);
        calls_.push_back(call);
        const auto failing = failures_.find(name);
        return failing == failures_.end() ? Result::success() : Result::failure(failing->second);
    }

    mutable std::mutex mutex_;
    std::vector<std::string> calls_;
    std::map<std::string, std::string> failures_;
};

}  // namespace platform
}  // namespace webhmi

#endif  // WEBHMI_PLATFORM_FAKE_OS_RESOURCES_H
