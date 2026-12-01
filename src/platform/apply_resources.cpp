// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/platform/apply_resources.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "webhmi/config/config.h"
#include "webhmi/platform/os_resources.h"

namespace webhmi {
namespace platform {

namespace {

SchedulerPolicy policy_of(config::SchedulerPolicy policy) {
    switch (policy) {
    case config::SchedulerPolicy::kOther:
        return SchedulerPolicy::kOther;
    case config::SchedulerPolicy::kBatch:
        return SchedulerPolicy::kBatch;
    case config::SchedulerPolicy::kIdle:
        return SchedulerPolicy::kIdle;
    }
    return SchedulerPolicy::kOther;
}

}  // namespace

bool ApplyReport::ok() const {
    return std::none_of(steps.begin(), steps.end(),
                        [](const AppliedStep& s) { return !s.result.ok; });
}

std::string ApplyReport::failure() const {
    const auto failed =
        std::find_if(steps.begin(), steps.end(), [](const AppliedStep& s) { return !s.result.ok; });
    return failed == steps.end() ? std::string() : failed->what + ": " + failed->result.message;
}

ApplyReport apply_resources(const config::Config& config, IOsResources* os) {
    ApplyReport report;
    // Runs one step, writes it down, and says whether to go on.
    const auto step = [&](std::string what, const Result& result) {
        report.steps.push_back({std::move(what), result});
        return result.ok;
    };

    const std::uint64_t descriptors =
        static_cast<std::uint64_t>(config.server.max_connections) + kReservedDescriptors;
    if (!step("open files " + std::to_string(descriptors),
              os->set_limit(Limit::kOpenFiles, descriptors))) {
        return report;
    }
    if (config.resources.memory_limit_bytes != 0 &&
        !step("memory " + std::to_string(config.resources.memory_limit_bytes) + " bytes",
              os->set_limit(Limit::kData, config.resources.memory_limit_bytes))) {
        return report;
    }
    // Every thread made from here on has this stack, whatever `ulimit -s` the process came with:
    // it is what the floor of the memory limit is made of.
    if (!step("thread stacks " + std::to_string(config::kThreadStackBytes) + " bytes",
              os->set_thread_stack(config::kThreadStackBytes))) {
        return report;
    }
    if (!config.resources.cpu_affinity.empty()) {
        std::string cpus;
        for (const std::uint32_t cpu : config.resources.cpu_affinity) {
            cpus += (cpus.empty() ? "" : ",") + std::to_string(cpu);
        }
        if (!step("CPUs " + cpus, os->set_cpu_affinity(config.resources.cpu_affinity))) {
            return report;
        }
    }
    const SchedulerPolicy policy = policy_of(config.resources.scheduler);
    if (!step(std::string("scheduler ") + to_string(policy), os->set_scheduler(policy))) {
        return report;
    }
    step("nice " + std::to_string(config.resources.nice),
         os->set_nice(static_cast<int>(config.resources.nice)));
    return report;
}

}  // namespace platform
}  // namespace webhmi
