// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: a directory tree that exists for the length of a test. It holds
// two directories side by side, `site/` (what a test serves) and `outside/` (what
// it must never reach), so a link or a path that escapes the one lands in the other.

#ifndef WEBHMI_TESTS_TEMP_TREE_H
#define WEBHMI_TESTS_TEMP_TREE_H

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <stdexcept>
#include <string>
#include <system_error>

namespace webhmi {
namespace testing_support {

class TempTree {
public:
    TempTree() {
        std::string pattern =
            (std::filesystem::temp_directory_path() / "webhmi-tree-XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        base_ = std::filesystem::canonical(pattern);
        std::filesystem::create_directories(site());
        std::filesystem::create_directories(outside());
    }
    ~TempTree() {
        std::error_code ec;
        std::filesystem::remove_all(base_, ec);
    }
    TempTree(const TempTree&)            = delete;
    TempTree& operator=(const TempTree&) = delete;

    std::filesystem::path site() const { return base_ / "site"; }
    std::filesystem::path outside() const { return base_ / "outside"; }

    // Writes `content` at `relative` below `dir`, making the directories above it.
    static void write(const std::filesystem::path& dir, const std::string& relative,
                      const std::string& content) {
        const std::filesystem::path path = dir / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out) {
            throw std::runtime_error("cannot write " + path.string());
        }
    }
    void write_site(const std::string& relative, const std::string& content) const {
        write(site(), relative, content);
    }

    // A symbolic link at `relative` below the site, pointing at `target` as written.
    void link_in_site(const std::string& relative, const std::filesystem::path& target) const {
        const std::filesystem::path path = site() / relative;
        std::filesystem::create_directories(path.parent_path());
        std::filesystem::create_symlink(target, path);
    }

private:
    std::filesystem::path base_;
};

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_TEMP_TREE_H
