// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include <atomic>
#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

// What this file pins down is the build environment, not any code of ours:
// that a cross build really produced code for the architecture it was asked
// for (and so really ran under the emulator), and the one property the RT<->web
// bridge will rely on, lock-free 32-bit atomics.

namespace {

const char* built_architecture() {
#if defined(__x86_64__)
    return "x86_64";
#elif defined(__aarch64__)
    return "aarch64";
#elif defined(__arm__)
    return "arm";
#else
    return "unknown";
#endif
}

}  // namespace

TEST(Platform, ArchitectureIsTheOneCMakeWasAskedFor) {
    EXPECT_STREQ(built_architecture(), WEBHMI_EXPECTED_ARCH);
}

TEST(Platform, PointerWidthIsTheOneCMakeWasAskedFor) {
    EXPECT_EQ(sizeof(void*), static_cast<std::size_t>(WEBHMI_EXPECTED_POINTER_BYTES));
}

// Shared memory between processes is only sound with atomics that need no
// lock: a lock-based fallback would use a process-private mutex. If this stops
// compiling on some target, the bridge cannot use std::atomic there.
//
// Use the constant, never the member function: with Clang and libstdc++ an
// unoptimised build turns std::atomic<T>::is_lock_free() into a call to
// __atomic_is_lock_free, which lives in libatomic and fails to link.
static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
              "32-bit atomics must be lock-free on every supported target");

TEST(Platform, ThirtyTwoBitAtomicsAreLockFree) {
    EXPECT_TRUE(std::atomic<std::uint32_t>::is_always_lock_free);
}
