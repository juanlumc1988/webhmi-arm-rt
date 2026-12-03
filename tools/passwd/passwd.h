// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// webhmi-passwd: makes the line of a user for the credentials file (docs/adr/0008).
//
//   webhmi-passwd --user NAME [--role viewer|operator] [--iterations N | --calibrate MS] [--stdin]
//
// The password is never an argument (it would be in `ps` and in the history of the shell): it is
// asked for on the terminal, twice and without echo, or with --stdin read as one line. The line
// is written to the standard output, to be appended to the file (chmod 600).
#ifndef WEBHMI_TOOLS_PASSWD_H
#define WEBHMI_TOOLS_PASSWD_H

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>
#include <vector>

namespace webhmi {
namespace passwd {

constexpr std::size_t kMinPasswordChars = 12;

struct Environment {
    // The password typed twice at the terminal; false if it could not be asked for or the two
    // were not the same (it says why on `err`).
    std::function<bool(std::string* password, std::ostream& err)> ask;
    // Microseconds that `iterations` of the derivation take on this machine.
    std::function<std::uint64_t(std::uint32_t iterations)> time_us;
};

// 0 done, 1 could not make the line, 2 the command line is wrong.
int run(const std::vector<std::string>& args, std::istream& in, std::ostream& out,
        std::ostream& err, const Environment& env);

// What `time_us` is in the command: the real derivation, timed.
std::uint64_t measure_us(std::uint32_t iterations);

}  // namespace passwd
}  // namespace webhmi

#endif  // WEBHMI_TOOLS_PASSWD_H
