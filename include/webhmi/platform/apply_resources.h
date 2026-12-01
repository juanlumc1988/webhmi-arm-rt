// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Puts a configuration's resource settings into effect on the process, through an
// IOsResources, in an order that is part of the contract:
//
//   1. the limit on open files   what the process may hold open, the connections of
//                                the profile and some room: a ceiling that is the second
//                                line behind the server's own cap on connections
//   2. the limit on memory       if the configuration sets one
//   3. the thread stacks         config::kThreadStackBytes for every thread made from here on,
//                                the size the floor of the memory limit is made of, and not
//                                the `ulimit -s` the process happens to have
//   4. the CPUs it may run on    if the configuration names any
//   5. the scheduling policy
//   6. the niceness
//
// The restrictions on what is taken come first, and the changes of priority last, so that a
// failure part way leaves the process restricted and not promoted. It stops at the first
// failure: a configuration whose limits could not be put into effect is not run with some
// of them, and the failure says which step, so that the daemon can refuse to start.
//
// It has to run before the threads of the server exist: the stack size, the CPUs, the policy
// and the niceness belong to the thread that sets them, or are the default for the ones made
// afterwards, and are inherited by the ones it creates.

#ifndef WEBHMI_PLATFORM_APPLY_RESOURCES_H
#define WEBHMI_PLATFORM_APPLY_RESOURCES_H

#include <cstdint>
#include <string>
#include <vector>

#include "webhmi/config/config.h"
#include "webhmi/platform/os_resources.h"

namespace webhmi {
namespace platform {

// Descriptors the process needs besides its connections: the listening socket, the shared
// memory, the front end while it is read, the log, and the library's own.
constexpr std::uint32_t kReservedDescriptors = 64;

struct AppliedStep {
    std::string what;  // "nice 10", "open files 80"
    Result result;
};

struct ApplyReport {
    std::vector<AppliedStep>
        steps;  // those that were tried, in order, the last one failed if any did

    bool ok() const;

    // The first failure as "nice 19: setpriority: ...", or empty if there was none.
    std::string failure() const;
};

ApplyReport apply_resources(const config::Config& config, IOsResources* os);

}  // namespace platform
}  // namespace webhmi

#endif  // WEBHMI_PLATFORM_APPLY_RESOURCES_H
