// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: memory aligned to a cache line, the way a shared-memory region
// is, and filled with a pattern rather than zeros, because the code under test
// must not depend on the memory it is given being clean.

#ifndef WEBHMI_TESTS_ALIGNED_MEMORY_H
#define WEBHMI_TESTS_ALIGNED_MEMORY_H

#include <cstddef>
#include <cstring>
#include <new>

#include "webhmi/bridge/contract.h"

namespace webhmi {
namespace testing_support {

class AlignedMemory {
public:
    explicit AlignedMemory(std::size_t bytes)
        : bytes_(bytes),
          memory_(::operator new(bytes, std::align_val_t{webhmi::bridge::kCacheLine})) {
        std::memset(memory_, 0xA5, bytes_);
    }
    ~AlignedMemory() { ::operator delete(memory_, std::align_val_t{webhmi::bridge::kCacheLine}); }
    AlignedMemory(const AlignedMemory&)            = delete;
    AlignedMemory& operator=(const AlignedMemory&) = delete;

    void* get() { return memory_; }
    std::size_t size() const { return bytes_; }

    // The start of the memory seen as a control block, for tests that move the
    // counters or check an invariant directly.
    template <typename Control> Control* as() { return static_cast<Control*>(memory_); }

private:
    std::size_t bytes_;
    void* memory_;
};

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_ALIGNED_MEMORY_H
