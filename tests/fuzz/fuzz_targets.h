// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The table of the targets, for the program that replays the corpus. Each target is also a
// libFuzzer entry point when it is built on its own (WEBHMI_FUZZ): the same source, with the
// entry point under its own name for the replay (see CMakeLists.txt).

#ifndef WEBHMI_TESTS_FUZZ_TARGETS_H
#define WEBHMI_TESTS_FUZZ_TARGETS_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace webhmi {
namespace fuzz {

struct Target {
    const char* name;
    int (*run)(const std::uint8_t* data, std::size_t size);
};

const std::vector<Target>& targets();

}  // namespace fuzz
}  // namespace webhmi

#endif  // WEBHMI_TESTS_FUZZ_TARGETS_H
