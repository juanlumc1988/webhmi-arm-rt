// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/daemon/options.h"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "webhmi/config/config.h"

namespace webhmi {
namespace daemon {

namespace {

// A decimal number of digits only, in [minimum, maximum]. No sign, no space, no
// "0x": what strtoull would accept besides is exactly what a typo looks like.
bool parse_number(const char* text, std::uint64_t minimum, std::uint64_t maximum,
                  std::uint64_t* out) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    for (const char* c = text; *c != '\0'; ++c) {
        if (*c < '0' || *c > '9') {
            return false;
        }
    }
    errno                          = 0;
    char* end                      = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (errno != 0 || *end != '\0' || value < minimum || value > maximum) {
        return false;
    }
    *out = value;
    return true;
}

constexpr std::uint64_t kMaxThreads = 64;
constexpr std::uint64_t kMaxStaleMs = 24ULL * 60ULL * 60ULL * 1000ULL;

}  // namespace

std::string usage_text() {
    return "usage: webhmid [options]\n"
           "\n"
           "The web side of the HMI: serves the API (and the front end, if given a\n"
           "directory) and reads the real-time process through shared memory. It starts\n"
           "whether or not the real-time process is running, and shows which.\n"
           "\n"
           "It runs with a resource profile (dedicated, shared or minimal) and the file laid\n"
           "over it, which it applies to itself: the CPUs it may use, its priority, its limits\n"
           "on files and memory, and the connections, timeouts and body size of the server.\n"
           "\n"
           "  --config FILE      the configuration file (JSON, see docs/config/)\n"
           "  --profile NAME     the profile; wins over the file's (default shared)\n"
           "  --print-config     print the configuration that results, and exit\n"
           "\n"
           "Each of these overrides one setting of the configuration, for this run:\n"
           "  --listen ADDR      address to listen on\n"
           "  --port N           port, 0 for any free one\n"
           "  --threads N        requests served at once, 1-64\n"
           "  --region NAME      shared-memory region of the real-time process\n"
           "  --stale-ms N       a status older than this is stale\n"
           "  --static-dir DIR   serve the front end found in DIR, read once at start\n"
           "  --auth MODE        authentication mode (none is the only one yet)\n"
           "\n"
           "  --version          print the version and exit\n"
           "  --help             this text\n"
           "\n"
           "Stops cleanly on SIGTERM or SIGINT. Exit status: 0 stopped by a signal,\n"
           "1 could not start, 2 bad command line.\n";
}

namespace {

bool is_value_option(const std::string& option) {
    return option == "--config" || option == "--profile" || option == "--listen" ||
           option == "--port" || option == "--threads" || option == "--region" ||
           option == "--stale-ms" || option == "--static-dir" || option == "--auth";
}

// A numeric option: its value in [minimum, maximum], or a message that says what
// was wrong and what is allowed.
bool take_number(const std::string& option, const char* value, std::uint64_t minimum,
                 std::uint64_t maximum, const char* allowed, std::uint64_t* out,
                 std::string* error) {
    if (parse_number(value, minimum, maximum, out)) {
        return true;
    }
    *error = "bad value '" + std::string(value) + "' for " + option + " (" + allowed + ")";
    return false;
}

// Applies one option that takes a value. False, with the reason, if the value is
// not acceptable.
bool apply_option(const std::string& option, const char* value, DaemonOptions* o,
                  std::string* error) {
    std::uint64_t number = 0;
    if (option == "--config") {
        o->config_file = value;
    } else if (option == "--profile") {
        o->profile = value;
    } else if (option == "--listen") {
        o->listen = value;
    } else if (option == "--region") {
        o->region = value;
    } else if (option == "--static-dir") {
        o->static_dir = value;
    } else if (option == "--auth") {
        o->auth = value;
    } else if (option == "--port") {
        if (!take_number(option, value, 0, 65535, "a number from 0 to 65535", &number, error)) {
            return false;
        }
        o->port = static_cast<std::uint16_t>(number);
    } else if (option == "--threads") {
        if (!take_number(option, value, 1, kMaxThreads, "a number from 1 to 64", &number, error)) {
            return false;
        }
        o->threads = static_cast<std::uint32_t>(number);
    } else {  // --stale-ms
        if (!take_number(option, value, 1, kMaxStaleMs, "a number of milliseconds, at most a day",
                         &number, error)) {
            return false;
        }
        o->stale_after_ms = number;
    }
    return true;
}

// The text of the configuration file, or false with the reason.
bool read_file(const std::string& path, std::string* text, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        *error = "cannot read the configuration file '" + path + "'";
        return false;
    }
    // One byte more than the limit, so that a file over it is seen to be, and refused by the
    // configuration reader with its own message, without reading all of a file that is not one.
    std::string data(config::kMaxConfigBytes + 1, '\0');
    in.read(data.data(), static_cast<std::streamsize>(data.size()));
    data.resize(static_cast<std::size_t>(in.gcount()));
    if (in.bad()) {
        *error = "cannot read the configuration file '" + path + "'";
        return false;
    }
    *text = std::move(data);
    return true;
}

std::string lines_of(const std::vector<config::Diagnostic>& problems) {
    std::string out;
    for (const config::Diagnostic& d : problems) {
        out += (out.empty() ? "" : "\n") + config::format(d);
    }
    return out;
}

}  // namespace

ParseResult parse_options(int argc, const char* const* argv, DaemonOptions* out,
                          std::string* error) {
    DaemonOptions o;
    std::string reason;
    const auto bad = [&]() {
        if (error != nullptr) {
            *error = reason;
        }
        return ParseResult::kBad;
    };

    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--help") {
            return ParseResult::kHelp;
        }
        if (option == "--version") {
            return ParseResult::kVersion;
        }
        if (option == "--print-config") {
            o.print_config = true;
            continue;
        }
        if (!is_value_option(option)) {
            reason = "unknown option '" + option + "'";
            return bad();
        }
        if (i + 1 >= argc) {
            reason = "option '" + option + "' needs a value";
            return bad();
        }
        if (!apply_option(option, argv[++i], &o, &reason)) {
            return bad();
        }
    }
    if (o.listen.has_value() && o.listen->empty()) {
        reason = "--listen needs an address";
        return bad();
    }
    *out = o;
    return ParseResult::kRun;
}

bool resolve_configuration(const DaemonOptions& options, config::Config* out, std::string* error) {
    std::string text = "{}";
    if (!options.config_file.empty() && !read_file(options.config_file, &text, error)) {
        return false;
    }
    const config::LoadResult loaded = config::load_config(text, options.profile);
    if (!loaded.ok()) {
        *error =
            (options.config_file.empty() ? std::string("the configuration")
                                         : "the configuration file '" + options.config_file + "'") +
            " is not valid:\n" + lines_of(loaded.problems);
        return false;
    }

    config::Config c = loaded.config;
    if (options.listen.has_value()) {
        c.server.listen = *options.listen;
    }
    if (options.port.has_value()) {
        c.server.port = *options.port;
    }
    if (options.threads.has_value()) {
        c.server.threads = *options.threads;
    }
    if (options.region.has_value()) {
        c.bridge.region = *options.region;
    }
    if (options.stale_after_ms.has_value()) {
        c.bridge.stale_after_ms = static_cast<std::uint32_t>(*options.stale_after_ms);
    }
    if (options.static_dir.has_value()) {
        c.frontend.static_dir = *options.static_dir;
    }
    if (options.auth.has_value()) {
        c.auth.mode = *options.auth;
    }

    // An override can contradict what it is laid over (more threads than the profile's
    // connections), and the whole has to be valid, not only its parts.
    const std::vector<config::Diagnostic> problems = config::validate(c);
    if (!problems.empty()) {
        *error = "the configuration is not valid with the options given:\n" + lines_of(problems);
        return false;
    }
    *out = c;
    return true;
}

}  // namespace daemon
}  // namespace webhmi
