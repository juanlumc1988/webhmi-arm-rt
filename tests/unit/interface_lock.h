// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What the freeze of the interfaces needs (docs/adr/0009, sections 2 and 3): to read a version, to
// compare two, to write a document in a form that does not change when it is only reformatted, to
// take its digest with this tree's own SHA-256, and to say what is wrong when the lock does not
// agree with a document. In a header of the tests, and not in the test, so that these pieces are
// tested on their own: a freeze that cannot tell a changed document from an unchanged one is worse
// than none.
#ifndef WEBHMI_TESTS_INTERFACE_LOCK_H
#define WEBHMI_TESTS_INTERFACE_LOCK_H

#include <nlohmann/json.hpp>  // IWYU pragma: keep

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "webhmi/security/sha256.h"

namespace webhmi {
namespace testing_support {

struct SemVer {
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    std::uint32_t patch = 0;
};

inline int compare(const SemVer& a, const SemVer& b) {
    if (a.major != b.major) {
        return a.major < b.major ? -1 : 1;
    }
    if (a.minor != b.minor) {
        return a.minor < b.minor ? -1 : 1;
    }
    if (a.patch != b.patch) {
        return a.patch < b.patch ? -1 : 1;
    }
    return 0;
}

// "1.2.3", or "1.2" when `with_patch` is false: numbers of up to nine digits, none with a leading
// zero (so "1.02.3" and "1.2.3.4" are not versions), nothing before, after or between.
inline bool parse_semver(std::string_view text, bool with_patch, SemVer* out) {
    std::array<std::uint32_t, 3> parts{};
    const std::size_t wanted = with_patch ? 3 : 2;
    std::size_t part         = 0;
    std::size_t i            = 0;
    while (part < wanted) {
        const std::size_t begin = i;
        std::uint32_t value     = 0;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])) != 0) {
            value = value * 10U + static_cast<std::uint32_t>(text[i] - '0');
            ++i;
        }
        const std::size_t digits = i - begin;
        if (digits == 0 || digits > 9 || (digits > 1 && text[begin] == '0')) {
            return false;
        }
        parts[part++] = value;
        if (part < wanted) {
            if (i >= text.size() || text[i] != '.') {
                return false;
            }
            ++i;
        }
    }
    if (i != text.size()) {
        return false;
    }
    *out = SemVer{parts[0], parts[1], parts[2]};
    return true;
}

// A JSON document as one line with its keys in order: what a reader sees, with none of what an
// editor does to it.
inline std::string canonical_json(const nlohmann::json& document) {
    return document.dump();
}

namespace detail {

inline bool is_word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// The end of the literal that opens at `begin` (a quote), with its escapes.
inline std::size_t end_of_literal(std::string_view text, std::size_t begin) {
    const char quote = text[begin];
    std::size_t i    = begin + 1;
    while (i < text.size() && text[i] != quote) {
        i += text[i] == '\\' ? 2U : 1U;
    }
    return i < text.size() ? i + 1 : text.size();
}

}  // namespace detail

// A C++ header without its comments and without the layout of its text: no space except where two
// words would run into one, so that clang-format changing a line is not a change of the contract
// and a different number, name or type is. Strings and characters are kept as they are.
inline std::string canonical_header(std::string_view text) {
    std::string out;
    bool pending_space = false;
    std::size_t i      = 0;
    const auto emit    = [&](char c) {
        if (pending_space && !out.empty() && detail::is_word_char(out.back()) &&
            detail::is_word_char(c)) {
            out.push_back(' ');
        }
        pending_space = false;
        out.push_back(c);
    };
    while (i < text.size()) {
        const char c    = text[i];
        const char next = i + 1 < text.size() ? text[i + 1] : '\0';
        if (c == '/' && next == '/') {
            while (i < text.size() && text[i] != '\n') {
                ++i;
            }
            pending_space = true;
        } else if (c == '/' && next == '*') {
            const std::size_t close = text.find("*/", i + 2);
            i                       = close == std::string_view::npos ? text.size() : close + 2;
            pending_space           = true;
        } else if (c == '"' || c == '\'') {
            const std::size_t end = detail::end_of_literal(text, i);
            emit(c);
            out.append(text.substr(i + 1, end - i - 1));
            i = end;
        } else if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            pending_space = true;
            ++i;
        } else {
            emit(c);
            ++i;
        }
    }
    return out;
}

inline std::string sha256_hex(std::string_view data) {
    static const char kDigits[]         = "0123456789abcdef";
    const security::Sha256Digest digest = security::sha256(data);
    std::string out;
    out.reserve(digest.size() * 2);
    for (const std::uint8_t byte : digest) {
        out.push_back(kDigits[byte >> 4U]);
        out.push_back(kDigits[byte & 0x0FU]);
    }
    return out;
}

// What is wrong, in a sentence that says what to do, when the lock of one interface (`entry`, its
// object of the lock file) does not hold the document as it is now (`digest_now`) as the version
// that it says it is (`version`). Empty when it does.
inline std::string freeze_problem(const nlohmann::json& entry, const std::string& name,
                                  const std::string& version, const std::string& digest_now) {
    const auto versions = entry.find("versions");
    if (versions == entry.end() || !versions->is_object()) {
        return name + ": the lock has no \"versions\" object";
    }
    const auto frozen = versions->find(version);
    if (frozen == versions->end() || !frozen->is_string()) {
        return name + " is at version " + version + ", which the lock does not hold: add \"" +
               version + "\": \"" + digest_now +
               "\" to docs/interfaces.lock.json (a version that is raised is frozen with the "
               "document it releases)";
    }
    if (frozen->get<std::string>() != digest_now) {
        return name + " changed and its version, " + version + ", did not: the lock freezes " +
               frozen->get<std::string>() + " and the document is now " + digest_now +
               ". Raise the version by the rule of docs/adr/0009 (section 2) and add its entry; an "
               "entry of a version that was released is never edited";
    }
    return "";
}

// What is wrong when the lock holds a version that is not one, or one that is newer than the
// document's: such an entry freezes something that does not exist yet. `with_patch` is the form of
// this interface's versions.
inline std::string newer_entry_problem(const nlohmann::json& entry, const std::string& name,
                                       const SemVer& current, bool with_patch) {
    const auto versions = entry.find("versions");
    if (versions == entry.end() || !versions->is_object()) {
        return "";
    }
    for (const auto& item : versions->items()) {
        SemVer held;
        if (!parse_semver(item.key(), with_patch, &held)) {
            return name + ": \"" + item.key() + "\" in the lock is not a version";
        }
        if (compare(held, current) > 0) {
            return name + ": the lock holds " + item.key() + ", which is newer than the document";
        }
    }
    return "";
}

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_INTERFACE_LOCK_H
