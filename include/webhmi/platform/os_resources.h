// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What the web side asks of the operating system for itself, behind an interface: which
// CPUs it may run on, how it is scheduled, how nice it is, how much it may take. These
// are what lets it share a machine with a real-time process without taking from it,
// so they are applied (apply_resources.h) and not only configured; and they are behind an
// interface so that what is applied, and in what order, can be tested without
// changing the test process, and so that a platform that is not Linux has a place to
// differ.
//
// Everything here is the calling thread's or the process's own, and is inherited by the
// threads created afterwards. That is why the settings are applied before the server
// starts its threads: on Linux, `nice` and the scheduling policy belong to the thread, and
// a thread that already exists keeps what it had.

#ifndef WEBHMI_PLATFORM_OS_RESOURCES_H
#define WEBHMI_PLATFORM_OS_RESOURCES_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace webhmi {
namespace platform {

// The outcome of one request: either it was done, or why not, in words that name the
// call and the reason from the system ("sched_setaffinity: Invalid argument").
struct Result {
    bool ok = true;
    std::string message;

    static Result success() { return {}; }
    static Result failure(std::string why) {
        Result r;
        r.ok      = false;
        r.message = std::move(why);
        return r;
    }
};

// How the thread is scheduled. Real-time policies are not here, on purpose: the web side
// must never compete with the real-time one.
enum class SchedulerPolicy {
    kOther,  // SCHED_OTHER
    kBatch,  // SCHED_BATCH
    kIdle    // SCHED_IDLE
};

const char* to_string(SchedulerPolicy policy);

// The limits of the process that can be set.
enum class Limit {
    kOpenFiles,  // RLIMIT_NOFILE: the most file descriptors, sockets included
    kData        // RLIMIT_DATA: the heap and the private writable mappings
};

const char* to_string(Limit limit);

class IOsResources {
public:
    IOsResources()                               = default;
    IOsResources(const IOsResources&)            = delete;
    IOsResources& operator=(const IOsResources&) = delete;
    virtual ~IOsResources()                      = default;

    // Restricts the calling thread, and the threads it creates afterwards, to `cpus`.
    // Fails if none of them exists on this machine.
    virtual Result set_cpu_affinity(const std::vector<std::uint32_t>& cpus) = 0;

    virtual Result set_scheduler(SchedulerPolicy policy) = 0;

    // Makes the calling thread nicer (0 to 19). Never lower than it is: lowering is a
    // privilege, and the web side asks for none.
    virtual Result set_nice(int nice) = 0;

    // Locks the memory of the process in RAM, and what it maps from now on if
    // `include_future`. Not asked for by any profile (it is for the real-time process to
    // do); it is here because a deployment may want it, and fails, saying so, when the
    // locked-memory limit does not allow it.
    virtual Result lock_memory(bool include_future) = 0;

    // Makes every thread created from now on have a stack of `bytes`, whatever the process
    // was started with (`ulimit -s`). Threads that exist keep theirs. Not a setting of the
    // configuration: the memory limit's floor is made of these stacks (config::
    // kThreadStackBytes), so the daemon fixes them before it creates a thread.
    virtual Result set_thread_stack(std::uint64_t bytes) = 0;

    // Sets the soft and hard limit of the process to `value`. Never above the hard limit
    // that is there, which is the service manager's (LimitNOFILE=, MemoryMax=): a limit
    // is lowered here, not raised past what was granted.
    virtual Result set_limit(Limit limit, std::uint64_t value) = 0;
};

}  // namespace platform
}  // namespace webhmi

#endif  // WEBHMI_PLATFORM_OS_RESOURCES_H
