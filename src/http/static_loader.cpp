// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The part of StaticSite that touches the file system: reading a directory into
// the table that serve() answers from. Kept in its own file so that everything a
// client can reach (static_site.cpp) has no file-system code in it at all.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "webhmi/http/static_site.h"

namespace webhmi {
namespace http {

namespace {

namespace fs = std::filesystem;

constexpr const char* kGzipSuffix = ".gz";

// True if `path` is `base` or below it. Both must be canonical (no symlinks, no
// dot segments), which is what makes the comparison of their text sound.
bool is_within(const fs::path& base, const fs::path& path) {
    const fs::path relative = path.lexically_relative(base);
    return !relative.empty() && *relative.begin() != "..";
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// What to do with one entry of the tree.
struct Decision {
    enum Action {
        kEnter,     // a directory: the iterator goes into it
        kSkip,      // left out, for `reason`
        kSkipTree,  // a directory left out with everything below it, for `reason`
        kRead       // a file to serve, whose contents are at `source`
    };
    Action action = kSkip;
    fs::path source;
    std::string reason;
};

Decision skip(std::string reason) {
    Decision d;
    d.reason = std::move(reason);
    return d;
}

// A link is served only if it resolves to a regular file inside the root; it is
// then served under its own name, from where it points.
Decision classify_link(const fs::path& base, const fs::path& link) {
    std::error_code ec;
    const fs::path target = fs::canonical(link, ec);
    if (ec) {
        return skip("a link that cannot be resolved");
    }
    if (!is_within(base, target)) {
        return skip("a link that leaves the root");
    }
    if (!fs::is_regular_file(target, ec)) {
        return skip("a link to something that is not a regular file");
    }
    Decision d;
    d.action = Decision::kRead;
    d.source = target;
    return d;
}

Decision classify(const fs::directory_entry& entry, const fs::path& base) {
    std::error_code ec;
    const bool is_link     = entry.is_symlink(ec);
    const std::string name = entry.path().filename().string();
    if (!name.empty() && name.front() == '.') {
        Decision d = skip("hidden");
        if (!is_link && entry.is_directory(ec)) {
            d.action = Decision::kSkipTree;
        }
        return d;
    }
    if (is_link) {
        return classify_link(base, entry.path());
    }
    if (entry.is_directory(ec)) {
        Decision d;
        d.action = Decision::kEnter;
        return d;
    }
    if (!entry.is_regular_file(ec)) {
        return skip("not a regular file");
    }
    Decision d;
    d.action = Decision::kRead;
    d.source = entry.path();
    return d;
}

// How much has been read so far, against the limits.
struct Tally {
    std::size_t files = 0;
    std::size_t bytes = 0;
};

// Reads the file at `source`, which is served at `site_path`. False, with the
// reason, if it is over a limit, cannot be read, or is not the size it was when
// it was measured (it is being written to).
bool read_file(const fs::path& source, const std::string& site_path, const std::string& root,
               const StaticLimits& limits, Tally* tally, std::string* content, std::string* error) {
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(source, ec);
    if (ec) {
        *error = "cannot read '" + site_path + "': " + ec.message();
        return false;
    }
    if (tally->files >= limits.max_files) {
        *error = "more than " + std::to_string(limits.max_files) + " files under '" + root + "'";
        return false;
    }
    if (size > limits.max_file_bytes) {
        *error = "'" + site_path + "' is " + std::to_string(size) + " bytes, over the limit of " +
                 std::to_string(limits.max_file_bytes);
        return false;
    }
    if (size > limits.max_total_bytes - tally->bytes) {
        *error = "the files under '" + root + "' are over " +
                 std::to_string(limits.max_total_bytes) + " bytes together";
        return false;
    }

    std::ifstream in(source, std::ios::binary);
    if (!in) {
        *error = "cannot read '" + site_path + "'";
        return false;
    }
    std::string data(static_cast<std::size_t>(size), '\0');
    in.read(data.data(), static_cast<std::streamsize>(size));
    // Whole, and nothing more after it: a file that grows while it is read has
    // no one size to be checked against the limits.
    if (static_cast<std::uintmax_t>(in.gcount()) != size ||
        in.peek() != std::char_traits<char>::eof()) {
        *error = "'" + site_path + "' changed while it was being read";
        return false;
    }
    ++tally->files;
    tally->bytes += data.size();
    *content = std::move(data);
    return true;
}

// Every file under `base`, by the path it is served at. Entries that are left
// out are listed, with the reason, in `*skipped`.
bool collect(const fs::path& base, const std::string& root, const StaticLimits& limits,
             std::map<std::string, std::string>* files, std::vector<std::string>* skipped,
             std::string* error) {
    std::error_code ec;
    // Directory links are not followed (the default), so no loop is possible and
    // nothing outside the root is entered. A directory that cannot be read is an
    // error, not a silent gap in the site.
    fs::recursive_directory_iterator it(base, fs::directory_options::none, ec);
    if (ec) {
        *error = "cannot read '" + root + "': " + ec.message();
        return false;
    }
    Tally tally;
    for (const fs::recursive_directory_iterator end; it != end; it.increment(ec)) {
        if (ec) {
            *error = "cannot read inside '" + root + "': " + ec.message();
            return false;
        }
        const std::string site_path = "/" + it->path().lexically_relative(base).generic_string();
        Decision decision           = classify(*it, base);
        if (decision.action == Decision::kRead && !StaticSite::valid_path(site_path)) {
            decision = skip("a name that cannot be requested");
        }
        switch (decision.action) {
        case Decision::kEnter:
            break;
        case Decision::kSkipTree:
            it.disable_recursion_pending();
            skipped->push_back(site_path + ": " + decision.reason);
            break;
        case Decision::kSkip:
            skipped->push_back(site_path + ": " + decision.reason);
            break;
        case Decision::kRead: {
            std::string content;
            if (!read_file(decision.source, site_path, root, limits, &tally, &content, error)) {
                return false;
            }
            files->emplace(site_path, std::move(content));
            break;
        }
        }
    }
    return true;
}

}  // namespace

bool StaticSite::load_directory(const std::string& root, const StaticLimits& limits,
                                LoadReport* report, std::string* error) {
    std::string reason;
    const auto fail = [&]() {
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    };

    std::error_code ec;
    const fs::path base = fs::canonical(root, ec);
    if (ec) {
        reason = "cannot open '" + root + "': " + ec.message();
        return fail();
    }
    if (!fs::is_directory(base, ec)) {
        reason = "'" + root + "' is not a directory";
        return fail();
    }

    LoadReport local;
    std::map<std::string, std::string> files;  // site path -> contents
    if (!collect(base, root, limits, &files, &local.skipped, &reason)) {
        return fail();
    }
    if (files.empty()) {
        reason = "there is nothing to serve under '" + root + "'";
        return fail();
    }

    // A "x.gz" beside an "x" is the precompressed form of it, not a file of its
    // own. Added to a copy: if any of it fails the site is untouched.
    StaticSite staged = *this;
    std::set<std::string> variants;
    for (const auto& file : files) {
        if (ends_with(file.first, kGzipSuffix) &&
            files.count(file.first.substr(0, file.first.size() - 3)) != 0) {
            variants.insert(file.first);
        }
    }
    for (auto& file : files) {
        if (variants.count(file.first) != 0) {
            continue;
        }
        std::string gzip;
        const auto variant = files.find(file.first + kGzipSuffix);
        if (variant != files.end()) {
            gzip = std::move(variant->second);
        }
        if (!staged.add(file.first, std::move(file.second), std::move(gzip), &reason)) {
            return fail();
        }
    }

    local.files = staged.files_.size() - files_.size();
    local.bytes = staged.bytes_ - bytes_;
    *this       = std::move(staged);
    if (report != nullptr) {
        *report = std::move(local);
    }
    return true;
}

}  // namespace http
}  // namespace webhmi
