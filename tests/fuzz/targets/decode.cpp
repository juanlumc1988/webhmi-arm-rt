// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Percent-decoding and the query: what every request's path and query go through before anything
// else looks at them.

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "fuzz_input.h"
#include "webhmi/http/types.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);

    for (const bool plus_as_space : {false, true}) {
        std::string out;
        if (webhmi::http::percent_decode(text, plus_as_space, &out)) {
            // A decoding never makes the text longer, and what is not an escape is itself.
            FUZZ_CHECK(out.size() <= size);
        }
    }

    std::map<std::string, std::string> query;
    if (webhmi::http::parse_query(text, &query)) {
        for (const auto& [key, value] : query) {
            FUZZ_CHECK(key.size() <= size && value.size() <= size);
        }
    }
    return 0;
}
