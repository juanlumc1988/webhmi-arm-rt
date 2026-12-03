// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/security/credentials.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "webhmi/security/password.h"
#include "webhmi/security/role.h"

namespace webhmi {
namespace security {

namespace {

bool fail(std::string* error, const std::string& why) {
    if (error != nullptr) {
        *error = why;
    }
    return false;
}

// What `errno` says, from a function that may be called from more than one thread.
std::string errno_text(int number) {
    return std::error_code(number, std::generic_category()).message();
}

// One line, `name:hash:role`, into what it says; or false, with why.
bool parse_credential_line(std::string_view line, std::string* name, Credential* credential,
                           std::string* why) {
    const std::size_t first = line.find(':');
    const std::size_t last  = line.rfind(':');
    if (first == std::string_view::npos || first == last) {
        *why = "not name:hash:role";
        return false;
    }
    const std::string_view user = line.substr(0, first);
    const std::string_view hash = line.substr(first + 1, last - first - 1);
    const std::string_view role = line.substr(last + 1);
    if (hash.find(':') != std::string_view::npos) {
        *why = "not name:hash:role";
        return false;
    }
    if (!valid_user_name(user)) {
        *why = "the name is not 1 to 32 of a-z, 0-9, '.', '_' or '-'";
        return false;
    }
    if (!parse_password_hash(hash, &credential->hash, why)) {
        return false;
    }
    if (!parse_role(role, &credential->role)) {
        *why = "the role is not viewer or operator";
        return false;
    }
    *name = std::string(user);
    return true;
}

}  // namespace

bool valid_user_name(std::string_view name) {
    if (name.empty() || name.size() > kMaxUserName) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    });
}

bool Credentials::parse(std::string_view text, Credentials* out, std::string* error) {
    if (text.size() > kMaxCredentialBytes) {
        return fail(error, "the credentials are larger than " +
                               std::to_string(kMaxCredentialBytes) + " bytes");
    }
    Credentials result;
    std::size_t line_no = 0;
    std::size_t pos     = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        std::string_view line = text.substr(pos, end - pos);
        pos                   = end + 1;
        ++line_no;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "line " + std::to_string(line_no) + ": ";
        std::string name;
        Credential credential;
        std::string why;
        if (!parse_credential_line(line, &name, &credential, &why)) {
            return fail(error, where + why);
        }
        if (result.users_.size() >= kMaxUsers) {
            return fail(error, where + "more than " + std::to_string(kMaxUsers) + " users");
        }
        if (!result.users_.emplace(name, std::move(credential)).second) {
            std::string message = where;
            message.append("the name '").append(name).append("' is there twice");
            return fail(error, message);
        }
    }
    if (result.users_.empty()) {
        return fail(error, "there is no user: a login that nobody can make would lock the page");
    }
    *out = std::move(result);
    return true;
}

bool Credentials::load_file(const std::string& path, Credentials* out, std::string* error) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return fail(error, "cannot open " + path + ": " + errno_text(errno));
    }
    struct stat st {};
    std::string text;
    bool ok = true;
    if (::fstat(fd, &st) != 0) {
        ok = fail(error, "cannot examine " + path + ": " + errno_text(errno));
    } else if (!S_ISREG(st.st_mode)) {
        ok = fail(error, path + " is not a regular file");
    } else if ((st.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
        ok = fail(error, path + " can be reached by the group or others: chmod 600 it");
    } else if (st.st_uid != ::geteuid() && st.st_uid != 0) {
        ok = fail(error, path + " is not owned by the user the daemon runs as, or by root");
    } else if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > kMaxCredentialBytes) {
        ok =
            fail(error, path + " is larger than " + std::to_string(kMaxCredentialBytes) + " bytes");
    }
    while (ok) {
        char buffer[4096];
        const auto got = ::read(fd, buffer, sizeof(buffer));
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got < 0) {
            ok = fail(error, "cannot read " + path + ": " + errno_text(errno));
        } else if (got == 0) {
            break;
        } else {
            text.append(buffer, static_cast<std::size_t>(got));
            if (text.size() > kMaxCredentialBytes) {
                ok = fail(error, path + " is larger than " + std::to_string(kMaxCredentialBytes) +
                                     " bytes");
            }
        }
    }
    ::close(fd);
    if (!ok) {
        return false;
    }
    std::string why;
    if (!Credentials::parse(text, out, &why)) {
        return fail(error, path + ": " + why);
    }
    return true;
}

const Credential* Credentials::find(std::string_view name) const {
    const auto it = users_.find(name);
    return it == users_.end() ? nullptr : &it->second;
}

const Credential* Credentials::costliest() const {
    const Credential* best = nullptr;
    for (const auto& entry : users_) {
        if (best == nullptr || entry.second.hash.iterations > best->hash.iterations) {
            best = &entry.second;
        }
    }
    return best;
}

std::uint32_t Credentials::max_iterations() const {
    std::uint32_t most = 0;
    for (const auto& entry : users_) {
        most = std::max(most, entry.second.hash.iterations);
    }
    return most;
}

}  // namespace security
}  // namespace webhmi
