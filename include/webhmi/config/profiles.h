// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The resource profiles: what the web side does by default on a machine of a
// given kind. They are data (JSON, the same format and the same strict reading as
// a configuration file, and the same validation), not code that sets fields, so
// that what a profile means can be read, diffed and reviewed as what it is.
//
//   dedicated  cores to spare and the real-time side isolated: a larger pool, a
//              high telemetry rate, normal priority
//   shared     the default: the real-time side is present and resources medium;
//              one or two threads, a low priority, a cap on connections
//   minimal    a demanding real-time side and little CPU and RAM: one thread, very
//              few connections, a low rate, the lowest priority
//
// The figures are where to start, not measurements: they are to be tuned with the
// real hardware and the real real-time load (E7). The shape of the difference
// between the three is the point. `cpu_affinity` is empty in all of them: which
// cores are the web side's depends on the board, and it is for the file to say.

#ifndef WEBHMI_CONFIG_PROFILES_H
#define WEBHMI_CONFIG_PROFILES_H

#include <string>
#include <vector>

namespace webhmi {
namespace config {

// The profiles there are, in a fixed order (the default first is not implied:
// see kDefaultProfile).
std::vector<std::string> profile_names();

// The text of a profile, for tools and documentation. False if there is no such
// profile.
bool profile_json(const std::string& name, std::string* out);

}  // namespace config
}  // namespace webhmi

#endif  // WEBHMI_CONFIG_PROFILES_H
