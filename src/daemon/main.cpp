// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// webhmid: the web side of the HMI. All it does itself is the command line, the signals and
// the exit status; the rest is webhmi::daemon::Daemon.

#include <signal.h>  // NOLINT(modernize-deprecated-headers): sigset_t and sigwait are POSIX

#include <cstdio>
#include <string>
#include <utility>

#include "webhmi/bridge/contract.h"
#include "webhmi/config/config.h"
#include "webhmi/core/version.h"
#include "webhmi/daemon/daemon.h"
#include "webhmi/daemon/options.h"
#include "webhmi/platform/linux_os_resources.h"

namespace {

namespace daemon = webhmi::daemon;
namespace config = webhmi::config;

constexpr int kExitStopped      = 0;
constexpr int kExitCannotStart  = 1;
constexpr int kExitBadArguments = 2;

const char* signal_name(int signal_number) {
    return signal_number == SIGINT ? "SIGINT" : "SIGTERM";
}

}  // namespace

int main(int argc, char** argv) {
    daemon::DaemonOptions options;
    std::string error;
    switch (daemon::parse_options(argc, argv, &options, &error)) {
    case daemon::ParseResult::kHelp:
        std::fputs(daemon::usage_text().c_str(), stdout);
        return kExitStopped;
    case daemon::ParseResult::kVersion:
        std::printf("webhmid %s (api v1, bridge %u.%u)\n", webhmi::version(),
                    static_cast<unsigned>(webhmi::bridge::kVersionMajor),
                    static_cast<unsigned>(webhmi::bridge::kVersionMinor));
        return kExitStopped;
    case daemon::ParseResult::kBad:
        std::fprintf(stderr, "webhmid: %s\n\n%s", error.c_str(), daemon::usage_text().c_str());
        return kExitBadArguments;
    case daemon::ParseResult::kRun:
        break;
    }

    // What runs: the profile, the file over it, the options over that.
    config::Config configuration;
    if (!daemon::resolve_configuration(options, &configuration, &error)) {
        std::fprintf(stderr, "webhmid: cannot start: %s\n", error.c_str());
        return kExitCannotStart;
    }
    if (options.print_config) {
        std::fputs(config::to_json(configuration).c_str(), stdout);
        return kExitStopped;
    }

    // The signals are blocked before any thread exists, so that every thread the
    // server starts inherits that and the one signal-waiting thread, this one, is
    // the only one that ever receives them. No handler runs, so there is nothing
    // to be careful about inside one. A client that hangs up mid-response must
    // not kill the process either.
    sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &stop_signals, nullptr);
    ::signal(SIGPIPE, SIG_IGN);

    webhmi::platform::LinuxOsResources os;
    daemon::Daemon::Dependencies dependencies;
    dependencies.os  = &os;
    dependencies.log = [](config::LogLevel level, const std::string& line) {
        std::fprintf(stderr, "webhmid: %s%s\n", level == config::LogLevel::kWarn ? "warning: " : "",
                     line.c_str());
    };
    daemon::Daemon daemon_instance(std::move(dependencies));
    if (!daemon_instance.start(configuration, &error)) {
        std::fprintf(stderr, "webhmid: cannot start: %s\n", error.c_str());
        return kExitCannotStart;
    }
    // On stdout, once it is listening, and flushed: whatever started the daemon
    // (a test, a script, systemd's notify wrapper) may be waiting for this line,
    // and it is the only way to learn the port of `--port 0`.
    std::printf("webhmid: listening on %s:%u\n", configuration.server.listen.c_str(),
                static_cast<unsigned>(daemon_instance.port()));
    std::fflush(stdout);

    int received = 0;
    sigwait(&stop_signals, &received);
    std::fprintf(stderr, "webhmid: %s, stopping\n", signal_name(received));
    daemon_instance.stop();
    return kExitStopped;
}
