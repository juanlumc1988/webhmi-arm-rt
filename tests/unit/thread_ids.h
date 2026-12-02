// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: the threads of this process, from the system. What a connection costs in threads
// is the point of some tests. Ids and not a count, because a thread that ends while another starts
// must not hide it.

#ifndef WEBHMI_TESTS_THREAD_IDS_H
#define WEBHMI_TESTS_THREAD_IDS_H

#include <cstddef>
#include <filesystem>
#include <set>
#include <string>
#include <system_error>

namespace webhmi {
namespace testing_support {

using ThreadIds = std::set<std::string>;

inline ThreadIds threads_now() {
    ThreadIds ids;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task", ec)) {
        ids.insert(entry.path().filename().string());
    }
    return ids;
}

// How many of the threads now were not in `known`.
inline std::size_t threads_since(const ThreadIds& known) {
    std::size_t count = 0;
    for (const std::string& id : threads_now()) {
        count += known.count(id) == 0 ? 1U : 0U;
    }
    return count;
}

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_THREAD_IDS_H
