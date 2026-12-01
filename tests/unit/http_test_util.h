// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support for the HTTP tests.

#ifndef WEBHMI_TESTS_HTTP_TEST_UTIL_H
#define WEBHMI_TESTS_HTTP_TEST_UTIL_H

#include <string>
#include <string_view>

#include "webhmi/http/types.h"

namespace webhmi {
namespace testing_support {

// The value of a header, or "<absent>" if there is none. Comparing against a
// string means a missing header shows up as a failed comparison with a readable
// message, instead of a dereference of an empty optional.
template <typename Message> std::string header_of(const Message& message, std::string_view name) {
    const auto value = message.header(name);
    return value.has_value() ? std::string(*value) : std::string("<absent>");
}

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_HTTP_TEST_UTIL_H
