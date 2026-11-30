// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// A "latest value" mailbox for ONE producer and ONE consumer, in which neither
// ever waits for the other. C++11: shared with the real-time side
// (docs/adr/0001).
//
// This is the web -> RT direction. The RT side is the consumer: update() does
// at most one atomic exchange and never retries on data, however long the web
// side takes or however often it publishes. (A seqlock cannot give that: its
// reader retries while a write is in progress, and a writer preempted
// mid-write would stall an RT reader without bound.)
//
// Three buffers rotate between three roles: the producer's private back
// buffer, the consumer's private front buffer, and a hand-over buffer in
// between. `middle` holds the index of the hand-over buffer and a "new data"
// flag. publish() writes the back buffer, then swaps it with the hand-over
// buffer, setting the flag. update() swaps the front buffer with the hand-over
// buffer, but only if the flag is set. Each swap is one atomic exchange with
// acquire-release ordering: the release makes the buffer's contents visible to
// whoever receives it, and the acquire makes the previous owner's accesses
// happen-before the receiver's. Buffers are therefore never accessed by two
// sides at once, and they are plain memory, so ThreadSanitizer can check the
// protocol.
//
// If several values are published between two updates, the consumer sees only
// the last: this is a "latest value" channel, not a queue.
//
// Strictly, an atomic exchange is lock-free rather than wait-free: on a core
// built on load-linked/store-conditional (ARM) it can in principle be retried
// if another core disturbs the reservation, and only one other thread ever
// does. That is bounded in practice and independent of how much work the web
// side has to do, which is what matters for the RT side.
//
// `back` and `front` are kept in the shared control block, not in the views, so
// that either side can restart and find its buffer again.

#ifndef WEBHMI_BRIDGE_TRIPLE_BUFFER_H
#define WEBHMI_BRIDGE_TRIPLE_BUFFER_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>

#include "webhmi/bridge/contract.h"

namespace webhmi {
namespace bridge {

template <typename T> class TripleBuffer {
    static_assert(std::is_trivially_copyable<T>::value, "buffers are copied bytewise");
    static_assert(alignof(T) <= kCacheLine, "buffers start on a cache line boundary");

    static constexpr std::uint32_t kIndexMask = 3U;
    static constexpr std::uint32_t kNewData   = 4U;

public:
    TripleBuffer() noexcept : ctrl_(nullptr), buffers_(nullptr) {}

    static constexpr std::uint64_t bytes_for() { return mailbox_bytes(sizeof(T)); }

    // Lays a new mailbox out in `memory`, holding a zeroed value and no new
    // data. `memory` must be aligned to a cache line and `bytes` at least
    // bytes_for(). Call before any other view exists. Returns false, leaving
    // `out` untouched, if the arguments do not fit.
    static bool create(void* memory, std::size_t bytes, TripleBuffer* out) noexcept {
        if (out == nullptr || !fits(memory, bytes)) {
            return false;
        }
        auto* ctrl  = new (memory) MailboxControl;
        ctrl->back  = 0;
        ctrl->front = 2;
        ctrl->middle.store(1, std::memory_order_relaxed);  // hand-over buffer, nothing new
        const TripleBuffer view(ctrl);
        for (std::uint32_t i = 0; i < kMailboxBuffers; ++i) {
            std::memset(view.buffer(i), 0, sizeof(T));
        }
        std::atomic_thread_fence(std::memory_order_release);
        *out = view;
        return true;
    }

    // Opens a view on a mailbox that already exists, from either side and at
    // any time. Refuses a control block in which the three indices are not a
    // permutation of {0, 1, 2}, which no sequence of operations can produce.
    static bool attach(void* memory, std::size_t bytes, TripleBuffer* out) noexcept {
        if (out == nullptr || !fits(memory, bytes)) {
            return false;
        }
        auto* ctrl                 = static_cast<MailboxControl*>(memory);
        const std::uint32_t middle = ctrl->middle.load(std::memory_order_acquire);
        const std::uint32_t a      = ctrl->back;
        const std::uint32_t b      = ctrl->front;
        const std::uint32_t c      = middle & kIndexMask;
        if ((middle & ~(kIndexMask | kNewData)) != 0 || a >= kMailboxBuffers ||
            b >= kMailboxBuffers || c >= kMailboxBuffers || a == b || a == c || b == c) {
            return false;
        }
        *out = TripleBuffer(ctrl);
        return true;
    }

    bool valid() const noexcept { return ctrl_ != nullptr; }

    // ---- producer ----------------------------------------------------------

    // Makes `value` the one the consumer will see next. Replaces a value the
    // consumer has not picked up yet.
    void publish(const T& value) noexcept {
        const std::uint32_t back = ctrl_->back;
        std::memcpy(buffer(back), &value, sizeof(T));
        const std::uint32_t old =
            ctrl_->middle.exchange(back | kNewData, std::memory_order_acq_rel);
        ctrl_->back = old & kIndexMask;
    }

    // ---- consumer ----------------------------------------------------------

    // Takes the newest published value, if there is one the consumer has not
    // seen. Returns whether it did. At most one atomic exchange.
    bool update() noexcept {
        if ((ctrl_->middle.load(std::memory_order_relaxed) & kNewData) == 0) {
            return false;
        }
        const std::uint32_t old = ctrl_->middle.exchange(ctrl_->front, std::memory_order_acq_rel);
        ctrl_->front            = old & kIndexMask;
        return true;
    }

    // The value update() last took, or the zeroed initial one. Valid until the
    // next call to update().
    const T& latest() const noexcept { return *buffer(ctrl_->front); }

private:
    explicit TripleBuffer(MailboxControl* ctrl) noexcept
        : ctrl_(ctrl), buffers_(reinterpret_cast<unsigned char*>(ctrl) + sizeof(MailboxControl)) {}

    T* buffer(std::uint32_t index) const noexcept {
        return reinterpret_cast<T*>(buffers_ +
                                    static_cast<std::size_t>(index) *
                                        static_cast<std::size_t>(round_up(sizeof(T), kCacheLine)));
    }

    static bool fits(const void* memory, std::size_t bytes) noexcept {
        return memory != nullptr && reinterpret_cast<std::uintptr_t>(memory) % kCacheLine == 0 &&
               bytes >= bytes_for();
    }

    MailboxControl* ctrl_;
    unsigned char* buffers_;
};

}  // namespace bridge
}  // namespace webhmi

#endif  // WEBHMI_BRIDGE_TRIPLE_BUFFER_H
