// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: WEBHMI_SANITIZED is defined when the test is built with AddressSanitizer or
// ThreadSanitizer, which own the allocator and the threads of the process and map an enormous
// shadow memory, so that a test about the limits of the process, or about how it allocates,
// says nothing there.

#ifndef WEBHMI_TESTS_SANITIZED_H
#define WEBHMI_TESTS_SANITIZED_H

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
#define WEBHMI_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#define WEBHMI_SANITIZED 1
#endif
#endif

#endif  // WEBHMI_TESTS_SANITIZED_H
