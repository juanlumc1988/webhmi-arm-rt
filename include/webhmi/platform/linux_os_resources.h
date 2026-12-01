// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// IOsResources on Linux: sched_setaffinity, sched_setscheduler, setpriority, mlockall,
// setrlimit and pthread_setattr_default_np (glibc). These change the process that calls them, for
// good, so the tests that use them run in a child process of their own.

#ifndef WEBHMI_PLATFORM_LINUX_OS_RESOURCES_H
#define WEBHMI_PLATFORM_LINUX_OS_RESOURCES_H

#include <cstdint>
#include <vector>

#include "webhmi/platform/os_resources.h"

namespace webhmi {
namespace platform {

class LinuxOsResources final : public IOsResources {
public:
    Result set_cpu_affinity(const std::vector<std::uint32_t>& cpus) override;
    Result set_scheduler(SchedulerPolicy policy) override;
    Result set_nice(int nice) override;
    Result lock_memory(bool include_future) override;
    Result set_thread_stack(std::uint64_t bytes) override;
    Result set_limit(Limit limit, std::uint64_t value) override;
};

}  // namespace platform
}  // namespace webhmi

#endif  // WEBHMI_PLATFORM_LINUX_OS_RESOURCES_H
