// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// webhmi-rt-sim: the RT-process stand-in as a command. See rt_sim.h.

#include <signal.h>  // NOLINT(modernize-deprecated-headers): sigaction is POSIX, not in <csignal>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "rt_sim/rt_sim.h"
#include "webhmi/bridge/shm_region.h"

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int /*signal*/) {
    g_stop.store(true, std::memory_order_relaxed);
}

// strerror is not thread-safe, which would matter in a threaded program and
// does not here: this is a single-threaded command. One place to say so.
const char* errno_text(int error_number) {
    return std::strerror(error_number);  // NOLINT(concurrency-mt-unsafe)
}

void usage(std::FILE* out) {
    std::fprintf(
        out, "usage: webhmi-rt-sim [options]\n"
             "\n"
             "Stands in for the real-time process: owns the shared-memory region, writes\n"
             "telemetry and status to it, takes commands and setpoints from it, and reports\n"
             "what its own calls into the bridge cost.\n"
             "\n"
             "  --name NAME            region name, \"/webhmi\" by default. An existing region\n"
             "                         of the same shape is adopted, so a restart resumes it\n"
             "  --period-us N          loop period in microseconds (default 1000)\n"
             "  --duration-ms N        stop after N milliseconds (default 0: until a signal)\n"
             "  --telemetry-every N    one telemetry event every N cycles (default 1)\n"
             "  --telemetry-slots N    telemetry ring size, a power of two (default 1024)\n"
             "  --command-slots N      command ring size, a power of two (default 64)\n"
             "  --rt-priority N        run as SCHED_FIFO with priority N (1-99)\n"
             "  --cpu N                pin to CPU N\n"
             "  --mlock                lock all memory, so the loop takes no page faults\n"
             "  --no-prefault          do not touch the region's pages before the loop (to see\n"
             "                         what the page faults cost; they are touched by default)\n"
             "  --keep                 leave the region in place on exit\n"
             "  --quiet                no report at the end\n"
             "  --help                 this text\n");
}

// Parses a non-negative integer option value; false on anything else.
bool parse_u32(const char* text, std::uint32_t* out) {
    if (text == nullptr || *text == '\0' || *text == '-') {
        return false;
    }
    errno                     = 0;
    char* end                 = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (errno != 0 || *end != '\0' || value > 0xFFFFFFFFUL) {
        return false;
    }
    *out = static_cast<std::uint32_t>(value);
    return true;
}

struct Options {
    const char* name          = "/webhmi";
    std::uint32_t duration_ms = 0;
    std::uint32_t rt_priority = 0;
    std::uint32_t cpu         = 0;
    bool pin                  = false;
    bool mlock                = false;
    bool quiet                = false;
    bool prefault             = true;
    webhmi::rt_sim::Config config;
    webhmi::bridge::CreateOptions region;
};

enum class Parsed { kRun, kHelp, kBad };

// An option that takes a number: reads the value that follows it.
bool take_number(int argc, char** argv, int* i, std::uint32_t* out) {
    if (*i + 1 >= argc) {
        return false;
    }
    ++*i;
    return parse_u32(argv[*i], out);
}

// Handles one option; false if it is unknown, or its value is missing or bad.
bool apply_option(int argc, char** argv, int* i, Options* o) {
    const char* arg = argv[*i];
    const auto is   = [&](const char* name) { return std::strcmp(arg, name) == 0; };

    if (is("--name")) {
        if (*i + 1 >= argc) {
            return false;
        }
        o->name = argv[++*i];
        return true;
    }
    if (is("--period-us")) {
        return take_number(argc, argv, i, &o->config.period_us) && o->config.period_us >= 1;
    }
    if (is("--duration-ms")) {
        return take_number(argc, argv, i, &o->duration_ms);
    }
    if (is("--telemetry-every")) {
        return take_number(argc, argv, i, &o->config.telemetry_every) &&
               o->config.telemetry_every >= 1;
    }
    if (is("--telemetry-slots")) {
        return take_number(argc, argv, i, &o->region.layout.telemetry_slots);
    }
    if (is("--command-slots")) {
        return take_number(argc, argv, i, &o->region.layout.command_slots);
    }
    if (is("--rt-priority")) {
        return take_number(argc, argv, i, &o->rt_priority);
    }
    if (is("--cpu")) {
        o->pin = take_number(argc, argv, i, &o->cpu);
        return o->pin;
    }
    if (is("--mlock")) {
        o->mlock = true;
    } else if (is("--no-prefault")) {
        o->prefault = false;
    } else if (is("--keep")) {
        o->region.unlink_on_close = false;
    } else if (is("--quiet")) {
        o->quiet = true;
    } else {
        return false;
    }
    return true;
}

Parsed parse_arguments(int argc, char** argv, Options* o) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0) {
            return Parsed::kHelp;
        }
        // Named before the option consumes its value, which moves `i` past it:
        // the message must name the option, not the value that was wrong.
        const char* option = argv[i];
        if (!apply_option(argc, argv, &i, o)) {
            std::fprintf(stderr, "webhmi-rt-sim: bad or incomplete option '%s'\n\n", option);
            return Parsed::kBad;
        }
    }
    return Parsed::kRun;
}

// Best effort: without the privilege the simulator still runs, only without the
// property, and says so.
void set_up_process(const Options& o) {
    namespace rt = webhmi::rt_sim;
    if (o.pin && !rt::pin_to_cpu(static_cast<int>(o.cpu))) {
        std::fprintf(stderr, "webhmi-rt-sim: cannot pin to CPU %u: %s\n", o.cpu, errno_text(errno));
    }
    if (o.rt_priority != 0 && !rt::set_fifo_priority(static_cast<int>(o.rt_priority))) {
        std::fprintf(stderr, "webhmi-rt-sim: cannot use SCHED_FIFO priority %u: %s\n",
                     o.rt_priority, errno_text(errno));
    }
    if (o.mlock && !rt::lock_all_memory()) {
        std::fprintf(stderr, "webhmi-rt-sim: cannot lock memory: %s\n", errno_text(errno));
    }

    struct sigaction action;
    std::memset(&action, 0, sizeof(action));
    action.sa_handler = on_signal;
    ::sigemptyset(&action.sa_mask);
    ::sigaction(SIGINT, &action, nullptr);
    ::sigaction(SIGTERM, &action, nullptr);
}

}  // namespace

int main(int argc, char** argv) {
    namespace bridge = webhmi::bridge;

    Options options;
    options.region.on_existing = bridge::ExistingPolicy::kAdopt;
    switch (parse_arguments(argc, argv, &options)) {
    case Parsed::kHelp:
        usage(stdout);
        return 0;
    case Parsed::kBad:
        usage(stderr);
        return 2;
    case Parsed::kRun:
        break;
    }

    bridge::SharedRegion region;
    const bridge::OpenResult opened =
        bridge::SharedRegion::create(options.name, options.region, &region);
    if (!opened.ok()) {
        std::fprintf(stderr, "webhmi-rt-sim: cannot open region '%s': %s", options.name,
                     bridge::to_string(opened.status));
        if (opened.status == bridge::OpenStatus::kSystemError) {
            std::fprintf(stderr, " (%s)", errno_text(opened.error_number));
        }
        std::fprintf(stderr, "\n");
        return 1;
    }

    set_up_process(options);
    if (options.prefault) {
        region.prefault();
    }

    webhmi::rt_sim::RtSimulator simulator(&region, options.config);
    simulator.run(g_stop, static_cast<std::uint64_t>(options.duration_ms) * 1000000ULL);

    if (!options.quiet) {
        webhmi::rt_sim::print_report(stdout, options.config, simulator.stats(),
                                     region.telemetry().high_water(),
                                     region.telemetry().capacity());
    }
    return 0;
}
