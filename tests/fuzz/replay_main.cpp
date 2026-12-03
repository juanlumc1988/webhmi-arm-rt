// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Runs every fuzz target over its corpus, as an ordinary program: no libFuzzer, no sanitizer
// needed, so that what the fuzzing found stays found in every configuration (GCC, armv7 and
// aarch64 under qemu-user, the sanitizers). A corpus file that crashes a target is a regression.
//
//   webhmi-fuzz-replay <corpus-root> [target ...]
//
// <corpus-root>/<target>/ holds one file per input. A target with no file is an error: a seed
// corpus that went missing must not pass.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "fuzz_targets.h"

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <corpus-root> [target ...]\n", argv[0]);
        return 2;
    }
    const fs::path root = argv[1];
    const std::vector<std::string> wanted(argv + 2, argv + argc);

    int failures      = 0;
    std::size_t total = 0;
    for (const webhmi::fuzz::Target& target : webhmi::fuzz::targets()) {
        if (!wanted.empty()) {
            bool found = false;
            for (const std::string& w : wanted) {
                found = found || w == target.name;
            }
            if (!found) {
                continue;
            }
        }
        const fs::path dir = root / target.name;
        std::vector<fs::path> files;
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_regular_file()) {
                files.push_back(it->path());
            }
        }
        if (files.empty()) {
            std::fprintf(stderr, "%s: no corpus in %s\n", target.name, dir.string().c_str());
            ++failures;
            continue;
        }
        for (const fs::path& file : files) {
            std::ifstream in(file, std::ios::binary);
            const std::vector<char> bytes((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
            target.run(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
            ++total;
        }
        std::printf("%s: %zu inputs\n", target.name, files.size());
    }
    std::printf("replayed %zu inputs, %d targets without a corpus\n", total, failures);
    return failures == 0 ? 0 : 1;
}
