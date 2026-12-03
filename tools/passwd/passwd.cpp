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
    std::string user;
    security::Role role        = security::Role::kViewer;
    std::uint64_t iterations   = security::kDefaultIterations;
    std::uint64_t calibrate_ms = 0;
    bool from_stdin            = false;
    bool iterations_given      = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        const bool has_value = i + 1 < args.size();
        if (a == "--help" || a == "-h") {
            out << kUsage;
            return 0;
        }
        if (a == "--stdin") {
            from_stdin = true;
        } else if (a == "--user" && has_value) {
            user = args[++i];
        } else if (a == "--role" && has_value) {
            if (!security::parse_role(args[++i], &role)) {
                err << "webhmi-passwd: the role is viewer or operator\n";
                return 2;
            }
        } else if (a == "--iterations" && has_value) {
            if (!number(args[++i], &iterations)) {
                err << "webhmi-passwd: --iterations wants a number\n";
                return 2;
            }
            iterations_given = true;
        } else if (a == "--calibrate" && has_value) {
            if (!number(args[++i], &calibrate_ms) || calibrate_ms == 0) {
                err << "webhmi-passwd: --calibrate wants a number of milliseconds above 0\n";
                return 2;
            }
        } else {
            err << "webhmi-passwd: not understood: " << a << "\n" << kUsage;
            return 2;
        }
    }
    if (!security::valid_user_name(user)) {
        err << "webhmi-passwd: --user is needed: 1 to 32 of a-z, 0-9, '.', '_' or '-'\n";
        return 2;
    }
    if (iterations_given && calibrate_ms != 0) {
        err << "webhmi-passwd: --iterations and --calibrate are alternatives\n";
        return 2;
    }
    if (calibrate_ms != 0) {
        iterations = calibrated(calibrate_ms, env);
        err << "webhmi-passwd: " << iterations << " iterations take about " << calibrate_ms
            << " ms here\n";
    }
    if (iterations < security::kMinIterations || iterations > security::kMaxIterations) {
        err << "webhmi-passwd: the iterations are from " << security::kMinIterations << " to "
            << security::kMaxIterations << "\n";
        return 2;
    }

    std::string password;
    if (from_stdin) {
        if (!std::getline(in, password)) {
            err << "webhmi-passwd: no password on the standard input\n";
            return 1;
        }
        if (!password.empty() && password.back() == '\r') {
            password.pop_back();
        }
    } else if (!env.ask || !env.ask(&password, err)) {
        return 1;
    }
    if (password.size() < kMinPasswordChars || password.size() > security::kMaxPasswordBytes ||
        password.find('\0') != std::string::npos) {
        err << "webhmi-passwd: the password has to be " << kMinPasswordChars << " to "
            << security::kMaxPasswordBytes << " bytes\n";
        return 1;
    }
    security::PasswordHash hash;
    if (!security::make_password_hash(password, static_cast<std::uint32_t>(iterations), &hash)) {
        err << "webhmi-passwd: could not make the hash (no random bytes?)\n";
        return 1;
    }
    out << user << ':' << security::format_password_hash(hash) << ':' << security::to_string(role)
        << '\n';
    return 0;
}

}  // namespace passwd
}  // namespace webhmi
