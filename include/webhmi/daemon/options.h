// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The command line of webhmid, and how the configuration it runs with is made.
//
// What runs is a webhmi::config::Config: a resource profile with the configuration file
// laid over it (docs/config/). The command line can name the file and the profile, and
// each of the other options overrides one setting of the result, so that one setting can
// be changed for one run without editing a file. Nothing has a value of its own here: an
// option that is not given leaves what the profile and the file say.

#ifndef WEBHMI_DAEMON_OPTIONS_H
#define WEBHMI_DAEMON_OPTIONS_H

#include <cstdint>
#include <optional>
#include <string>

#include "webhmi/config/config.h"

namespace webhmi {
namespace daemon {

struct DaemonOptions {
    // The configuration file, read once at start; empty: no file, the profile as it is.
    std::string config_file;

    // The profile, which wins over the file's own; empty: the file's, or the default.
    std::string profile;

    // Overrides of single settings, each only if given.
    std::optional<std::string> listen;
    std::optional<std::uint16_t> port;
    std::optional<std::uint32_t> threads;
    std::optional<std::string> region;
    std::optional<std::uint64_t> stale_after_ms;
    std::optional<std::string> static_dir;
    std::optional<std::string> auth;

    // Print the configuration that results, as JSON, and exit without starting.
    bool print_config = false;
};

enum class ParseResult {
    kRun,      // go on and run with the options
    kHelp,     // --help: print usage_text() and exit 0
    kVersion,  // --version: print the version and exit 0
    kBad       // `*error` says what is wrong: print it and the usage and exit 2
};

// Reads the options of a command line (argv[0] is skipped). Each option takes
// its value as the next argument (`--print-config` takes none). A repeated option takes the
// last value. Does not touch the system: whether a file exists or a region is there is for
// starting the daemon to find out.
ParseResult parse_options(int argc, const char* const* argv, DaemonOptions* out,
                          std::string* error);

// The configuration the options describe: the file (if given) over the profile, then the
// overrides, then validated as a whole, since an override can contradict what it is laid
// over (more threads than connections). False, with every problem in `*error`, one to a line.
bool resolve_configuration(const DaemonOptions& options, config::Config* out, std::string* error);

std::string usage_text();

}  // namespace daemon
}  // namespace webhmi

#endif  // WEBHMI_DAEMON_OPTIONS_H
