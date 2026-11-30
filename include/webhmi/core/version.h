// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#ifndef WEBHMI_CORE_VERSION_H
#define WEBHMI_CORE_VERSION_H

namespace webhmi {

// The project version as "major.minor.patch", taken from the CMake project()
// call so there is one place to change it. Never null; the string has static
// storage duration.
const char* version() noexcept;

}  // namespace webhmi

#endif  // WEBHMI_CORE_VERSION_H
