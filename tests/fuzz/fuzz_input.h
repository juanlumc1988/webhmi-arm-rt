// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What the fuzz targets share (docs/adr/0008, section 7): a way to cut the bytes libFuzzer gives
// into the pieces of a request, and the check that makes a broken property a crash. Nothing here
// needs libFuzzer, so that the same targets run as an ordinary test over their corpus.

#ifndef WEBHMI_TESTS_FUZZ_INPUT_H
#define WEBHMI_TESTS_FUZZ_INPUT_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

// A property that does not hold is a crash: libFuzzer keeps the input that did it, and the replay
// of the corpus fails. (assert() is compiled out of the builds that matter.)
#define FUZZ_CHECK(condition)                                                                      \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            std::fprintf(stderr, "fuzz property failed: %s (%s:%d)\n", #condition, __FILE__,       \
                         __LINE__);                                                                \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)

namespace webhmi {
namespace fuzz {

class Input {
public:
    Input(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    bool empty() const { return pos_ >= size_; }
    std::size_t left() const { return size_ - pos_; }

    // One byte, or `fallback` once there are none.
    std::uint8_t byte(std::uint8_t fallback = 0) { return empty() ? fallback : data_[pos_++]; }

    // A string of at most `max` bytes: a byte says how long (modulo max + 1), and then that many
    // follow, or as many as there are.
    std::string str(std::size_t max) {
        const std::size_t want = byte() % (max + 1);
        const std::size_t n    = want < left() ? want : left();
        std::string out(reinterpret_cast<const char*>(data_ + pos_), n);
        pos_ += n;
        return out;
    }

    // Everything that is left.
    std::string rest() {
        std::string out(reinterpret_cast<const char*>(data_ + pos_), left());
        pos_ = size_;
        return out;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
};

}  // namespace fuzz
}  // namespace webhmi

#endif  // WEBHMI_TESTS_FUZZ_INPUT_H
