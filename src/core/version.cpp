// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/core/version.h"

#ifndef WEBHMI_VERSION_STRING
#error "WEBHMI_VERSION_STRING must be defined by the build system"
#endif

namespace webhmi {

const char* version() noexcept {
    return WEBHMI_VERSION_STRING;
}

}  // namespace webhmi
