// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The configuration file, as bytes: strict JSON, every key checked. What is accepted is valid
// (validate() finds nothing), and what is printed of it is accepted again as the same
// configuration.

#include <cstddef>
#include <cstdint>
#include <string>

#include "fuzz_input.h"
#include "webhmi/config/config.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    namespace config = webhmi::config;
    webhmi::fuzz::Input in(data, size);
    // The first byte picks a profile override (or none), the rest is the file.
    static const char* const kProfiles[] = {"", "dedicated", "shared", "minimal", "nonexistent"};
    const std::string profile            = kProfiles[in.byte() % 5];
    const std::string text               = in.rest();

    const config::LoadResult loaded = config::load_config(text, profile);
    if (!loaded.ok()) {
        for (const config::Diagnostic& d : loaded.problems) {
            FUZZ_CHECK(!config::format(d).empty());
        }
        return 0;
    }
    FUZZ_CHECK(config::validate(loaded.config).empty());

    // What the program prints with --print-config is a file it accepts, and means the same.
    const std::string printed      = config::to_json(loaded.config);
    const config::LoadResult again = config::load_config(printed);
    FUZZ_CHECK(again.ok());
    FUZZ_CHECK(config::to_json(again.config) == printed);
    return 0;
}
