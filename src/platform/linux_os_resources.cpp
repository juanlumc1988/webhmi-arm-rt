// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/platform/linux_os_resources.h"

#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <system_error>
#include <vector>

#include "webhmi/platform/os_resources.h"

namespace webhmi {
namespace platform {

namespace {

// "setpriority: Permission denied".
Result failed(const char* call, int error_number) {
    return Result::failure(std::string(call) + ": " +
                           std::generic_category().message(error_number));
}

std::string list_of(const std::vector<std::uint32_t>& cpus) {
    std::string list;
    for (const std::uint32_t cpu : cpus) {
        list += (list.empty() ? "" : ",") + std::to_string(cpu);
    }
    return list;
}

int resource_of(Limit limit) {
    return limit == Limit::kOpenFiles ? RLIMIT_NOFILE : RLIMIT_DATA;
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

const char* to_string(Limit limit) {
    return limit == Limit::kOpenFiles ? "open_files" : "data";
}

Result LinuxOsResources::set_cpu_affinity(const std::vector<std::uint32_t>& cpus) {
    if (cpus.empty()) {
        return Result::failure("set_cpu_affinity: no CPU given");
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    for (const std::uint32_t cpu : cpus) {
        if (cpu >= CPU_SETSIZE) {
            return Result::failure("set_cpu_affinity: CPU " + std::to_string(cpu) +
                                   " is beyond what this system can name");
        }
        CPU_SET(cpu, &set);
    }
    // Pid 0 is the calling thread: the threads it creates from now on inherit it.
    if (::sched_setaffinity(0, sizeof(set), &set) != 0) {
        const int error_number = errno;  // before anything below can change it
        return failed(("sched_setaffinity (CPUs " + list_of(cpus) + ")").c_str(), error_number);
    }
    // The system takes the CPUs that exist and are allowed and leaves out the rest without
    // an error, so a list with a CPU that is not there would be applied in part and quietly:
    // what is in effect is read back, and a CPU that is not in it is a failure.
    cpu_set_t effective;
    CPU_ZERO(&effective);
    if (::sched_getaffinity(0, sizeof(effective), &effective) != 0) {
        return failed("sched_getaffinity", errno);
    }
    std::string missing;
    for (const std::uint32_t cpu : cpus) {
        if (!CPU_ISSET(cpu, &effective)) {
            missing += (missing.empty() ? "" : ",") + std::to_string(cpu);
        }
    }
    if (!missing.empty()) {
        return Result::failure("sched_setaffinity: CPU " + missing +
                               " is not available to this process (it does not exist, is "
                               "offline, or is outside the cgroup's cpuset)");
    }
    return Result::success();
}

Result LinuxOsResources::set_scheduler(SchedulerPolicy policy) {
    int posix = SCHED_OTHER;
    switch (policy) {
    case SchedulerPolicy::kOther:
        posix = SCHED_OTHER;
        break;
    case SchedulerPolicy::kBatch:
        posix = SCHED_BATCH;
        break;
    case SchedulerPolicy::kIdle:
        posix = SCHED_IDLE;
        break;
    }
    sched_param parameters;
    std::memset(&parameters, 0, sizeof(parameters));  // none of these has a priority
    if (::sched_setscheduler(0, posix, &parameters) != 0) {
        return failed("sched_setscheduler", errno);
    }
    return Result::success();
}

Result LinuxOsResources::set_nice(int nice) {
    if (nice < 0 || nice > 19) {
        return Result::failure(
            "set_nice: " + std::to_string(nice) +
            " is not from 0 to 19: the web side never asks for a priority above normal");
    }
    if (::setpriority(PRIO_PROCESS, 0, nice) != 0) {
        return failed("setpriority", errno);
    }
    return Result::success();
}

Result LinuxOsResources::lock_memory(bool include_future) {
    const int flags = MCL_CURRENT | (include_future ? MCL_FUTURE : 0);
    if (::mlockall(flags) != 0) {
        return failed("mlockall", errno);
    }
    return Result::success();
}

Result LinuxOsResources::set_thread_stack(std::uint64_t bytes) {
#ifdef __GLIBC__
    if (bytes > std::numeric_limits<std::size_t>::max()) {
        return Result::failure("set_thread_stack: " + std::to_string(bytes) +
                               " bytes do not fit in an address of this machine");
    }
    pthread_attr_t attributes;
    int error = ::pthread_attr_init(&attributes);
    if (error != 0) {
        return failed("pthread_attr_init", error);
    }
    error = ::pthread_attr_setstacksize(&attributes, static_cast<std::size_t>(bytes));
    if (error != 0) {
        ::pthread_attr_destroy(&attributes);
        return failed("pthread_attr_setstacksize", error);
    }
    // What a thread created from now on starts with; the ones that exist keep their own.
    error = ::pthread_setattr_default_np(&attributes);
    ::pthread_attr_destroy(&attributes);
    return error == 0 ? Result::success() : failed("pthread_setattr_default_np", error);
#else
    (void)bytes;
    return Result::failure(
        "set_thread_stack: this C library has no pthread_setattr_default_np, so the size of the "
        "stacks would be the one the process was started with");
#endif
}

Result LinuxOsResources::set_limit(Limit limit, std::uint64_t value) {
    rlimit current;
    if (::getrlimit(resource_of(limit), &current) != 0) {
        return failed("getrlimit", errno);
    }
    // Only down: what is above the hard limit was not granted, and asking for it is a
    // configuration the machine does not allow, to be said and not worked around.
    if (current.rlim_max != RLIM_INFINITY && value > current.rlim_max) {
        return Result::failure(std::string("setrlimit (") + to_string(limit) +
                               "): " + std::to_string(value) + " is above the hard limit of " +
                               std::to_string(current.rlim_max) + " that the system grants");
    }
    rlimit wanted;
    wanted.rlim_cur = static_cast<rlim_t>(value);
    wanted.rlim_max = static_cast<rlim_t>(value);
    if (::setrlimit(resource_of(limit), &wanted) != 0) {
        return failed("setrlimit", errno);
    }
    return Result::success();
}

}  // namespace platform
}  // namespace webhmi
