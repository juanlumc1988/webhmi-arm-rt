// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The command line of webhmid. What is here is what the daemon needs to run
// today; the configuration file and the resource profiles (E3) will add to it,
// and the options will then override the file.

#ifndef WEBHMI_DAEMON_OPTIONS_H
#define WEBHMI_DAEMON_OPTIONS_H

#include <cstdint>
#include <string>

namespace webhmi {
namespace daemon {

struct DaemonOptions {
    // Where to listen. The loopback by default: nothing is exposed unasked, and
    // opening the daemon to a network is a decision, made with --listen.
    std::string listen = "127.0.0.1";
    std::uint16_t port = 8080;  // 0: any free port, printed when it is listening

    // Requests served at once; also the most threads the web side takes from the
    // machine, which is what lets the real-time side be left its CPUs.
    std::uint32_t threads = 2;

    // The shared-memory region the real-time process creates.
    std::string region = "/webhmi";

    // A status older than this is reported as stale.
    std::uint64_t stale_after_ms = 1000;

    // A directory with the front end. Empty: only the API is served.
    std::string static_dir;

    // "none" is the only mode there is yet; see http/auth.h.
    std::string auth = "none";
};

enum class ParseResult {
    kRun,      // go on and run with the options
    kHelp,     // --help: print usage_text() and exit 0
    kVersion,  // --version: print the version and exit 0
    kBad       // `*error` says what is wrong: print it and the usage and exit 2
};

// Reads the options of a command line (argv[0] is skipped). Each option takes
// its value as the next argument. A repeated option takes the last value. Does
// not touch the system: whether a region exists or a directory can be read is
// for starting the daemon to find out.
ParseResult parse_options(int argc, const char* const* argv, DaemonOptions* out,
                          std::string* error);

std::string usage_text();

}  // namespace daemon
}  // namespace webhmi

#endif  // WEBHMI_DAEMON_OPTIONS_H
