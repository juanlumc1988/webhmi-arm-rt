// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "passwd/passwd.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "webhmi/security/credentials.h"
#include "webhmi/security/password.h"
#include "webhmi/security/role.h"
#include "webhmi/security/sha256.h"

namespace webhmi {
namespace passwd {

namespace {

const char* kUsage =
    "usage: webhmi-passwd --user NAME [--role viewer|operator] [--iterations N | --calibrate MS]\n"
    "                     [--stdin]\n"
    "Writes name:hash:role for the credentials file. The password is asked for on the terminal,\n"
    "or with --stdin read as one line. --calibrate picks the iterations that take about MS\n"
    "milliseconds here (the default is 600000, and 100000 is the least).\n";

bool number(const std::string& text, std::uint64_t* out) {
    if (text.empty() || text.size() > 12 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return false;
    }
    *out = std::strtoull(text.c_str(), nullptr, 10);
    return true;
}

std::uint32_t calibrated(std::uint64_t target_ms, const Environment& env) {
    constexpr std::uint32_t kProbe = security::kMinIterations;
    const std::uint64_t took_us    = std::max<std::uint64_t>(1, env.time_us(kProbe));
    // The work is linear in the iterations.
    const std::uint64_t wanted = static_cast<std::uint64_t>(kProbe) * target_ms * 1000U / took_us;
    return static_cast<std::uint32_t>(
        std::clamp<std::uint64_t>(wanted, security::kMinIterations, security::kMaxIterations));
}

struct Options {
    std::string user;
    security::Role role        = security::Role::kViewer;
    std::uint64_t iterations   = security::kDefaultIterations;
    std::uint64_t calibrate_ms = 0;
    bool from_stdin            = false;
    bool iterations_given      = false;
};

bool takes_a_value(const std::string& name) {
    return name == "--user" || name == "--role" || name == "--iterations" || name == "--calibrate";
}

// The value of an option that has one, into the options; false, with why on `err`, if it is not
// one.
bool set_option(const std::string& name, const std::string& value, Options* options,
                std::ostream& err) {
    if (name == "--user") {
        options->user = value;
    } else if (name == "--role") {
        if (!security::parse_role(value, &options->role)) {
            err << "webhmi-passwd: the role is viewer or operator\n";
            return false;
        }
    } else if (name == "--iterations") {
        if (!number(value, &options->iterations)) {
            err << "webhmi-passwd: --iterations wants a number\n";
            return false;
        }
        options->iterations_given = true;
    } else if (!number(value, &options->calibrate_ms) || options->calibrate_ms == 0) {
        err << "webhmi-passwd: --calibrate wants a number of milliseconds above 0\n";
        return false;
    }
    return true;
}

// -1 to go on with what the options say, or the status of the command (--help is 0).
int read_options(const std::vector<std::string>& args, Options* options, std::ostream& out,
                 std::ostream& err) {
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--help" || a == "-h") {
            out << kUsage;
            return 0;
        }
        if (a == "--stdin") {
            options->from_stdin = true;
        } else if (!takes_a_value(a) || i + 1 >= args.size()) {
            err << "webhmi-passwd: not understood: " << a << "\n" << kUsage;
            return 2;
        } else if (!set_option(a, args[++i], options, err)) {
            return 2;
        }
    }
    return -1;
}

// The password, from the standard input or from the terminal. False, with why on `err`.
bool read_password(bool from_stdin, std::istream& in, const Environment& env, std::ostream& err,
                   std::string* password) {
    if (!from_stdin) {
        return env.ask && env.ask(password, err);
    }
    if (!std::getline(in, *password)) {
        err << "webhmi-passwd: no password on the standard input\n";
        return false;
    }
    if (!password->empty() && password->back() == '\r') {
        password->pop_back();
    }
    return true;
}

}  // namespace

std::uint64_t measure_us(std::uint32_t iterations) {
    std::array<std::uint8_t, security::kSha256Size> out{};
    const auto start = std::chrono::steady_clock::now();
    security::pbkdf2_hmac_sha256("calibration", "calibration-salt", iterations, out.data(),
                                 out.size());
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                          std::chrono::steady_clock::now() - start)
                                          .count());
}

int run(const std::vector<std::string>& args, std::istream& in, std::ostream& out,
        std::ostream& err, const Environment& env) {
    Options options;
    const int status = read_options(args, &options, out, err);
    if (status >= 0) {
        return status;
    }
    if (!security::valid_user_name(options.user)) {
        err << "webhmi-passwd: --user is needed: 1 to 32 of a-z, 0-9, '.', '_' or '-'\n";
        return 2;
    }
    if (options.iterations_given && options.calibrate_ms != 0) {
        err << "webhmi-passwd: --iterations and --calibrate are alternatives\n";
        return 2;
    }
    if (options.calibrate_ms != 0) {
        options.iterations = calibrated(options.calibrate_ms, env);
        err << "webhmi-passwd: " << options.iterations << " iterations take about "
            << options.calibrate_ms << " ms here\n";
    }
    if (options.iterations < security::kMinIterations ||
        options.iterations > security::kMaxIterations) {
        err << "webhmi-passwd: the iterations are from " << security::kMinIterations << " to "
            << security::kMaxIterations << "\n";
        return 2;
    }

    std::string password;
    if (!read_password(options.from_stdin, in, env, err, &password)) {
        return 1;
    }
    if (password.size() < kMinPasswordChars || password.size() > security::kMaxPasswordBytes ||
        password.find('\0') != std::string::npos) {
        err << "webhmi-passwd: the password has to be " << kMinPasswordChars << " to "
            << security::kMaxPasswordBytes << " bytes\n";
        return 1;
    }
    security::PasswordHash hash;
    if (!security::make_password_hash(password, static_cast<std::uint32_t>(options.iterations),
                                      &hash)) {
        err << "webhmi-passwd: could not make the hash (no random bytes?)\n";
        return 1;
    }
    out << options.user << ':' << security::format_password_hash(hash) << ':'
        << security::to_string(options.role) << '\n';
    return 0;
}

}  // namespace passwd
}  // namespace webhmi
