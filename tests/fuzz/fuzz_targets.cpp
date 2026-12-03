// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "fuzz_targets.h"

#include <cstddef>
#include <cstdint>
#include <vector>

// The entry point of each target, which the build gives a name of its own for the replay.
extern "C" {
int webhmi_fuzz_decode(const std::uint8_t* data, std::size_t size);
int webhmi_fuzz_router(const std::uint8_t* data, std::size_t size);
int webhmi_fuzz_config(const std::uint8_t* data, std::size_t size);
int webhmi_fuzz_ws_message(const std::uint8_t* data, std::size_t size);
int webhmi_fuzz_headers(const std::uint8_t* data, std::size_t size);
int webhmi_fuzz_credentials(const std::uint8_t* data, std::size_t size);
#ifdef WEBHMI_FUZZ_WITH_API
int webhmi_fuzz_login(const std::uint8_t* data, std::size_t size);
int webhmi_fuzz_chain(const std::uint8_t* data, std::size_t size);
int webhmi_fuzz_command(const std::uint8_t* data, std::size_t size);
#endif
}

namespace webhmi {
namespace fuzz {

const std::vector<Target>& targets() {
    static const std::vector<Target> all = {
        {"decode", webhmi_fuzz_decode},   {"router", webhmi_fuzz_router},
        {"config", webhmi_fuzz_config},   {"ws_message", webhmi_fuzz_ws_message},
        {"headers", webhmi_fuzz_headers}, {"credentials", webhmi_fuzz_credentials},
#ifdef WEBHMI_FUZZ_WITH_API
        {"login", webhmi_fuzz_login},     {"chain", webhmi_fuzz_chain},
        {"command", webhmi_fuzz_command},
#endif
    };
    return all;
}

}  // namespace fuzz
}  // namespace webhmi
