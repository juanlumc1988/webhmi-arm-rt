// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Single-producer single-consumer ring buffer over memory the caller provides,
// which in the bridge is a channel of the shared-memory region. C++11: shared
// with the real-time side (docs/adr/0001).
//
// What the real-time side needs from it, and gets:
//   * try_push() never blocks, never allocates and never takes a lock. It is
//     wait-free: a fixed number of steps whatever the consumer is doing.
//   * When the ring is full the new element is dropped and counted, never the
//     producer delayed. (With one producer the oldest cannot be overwritten
//     without touching the consumer's index, so the newest is the one lost.)
//   * Both indices are free-running 32-bit counters, masked into a slot on use.
//     Full and empty are told apart by their difference, which stays correct
//     across wraparound at 2^32, and no slot is sacrificed to do it.
//
// Memory ordering: the producer publishes a slot by storing `head` with release
// and the consumer reads it with acquire, so the slot's bytes are visible
// before the index that exposes them; the consumer returns a slot the same way
// through `tail`. Each side's own index is read relaxed, since only it writes.
// Each side also keeps a private copy of the other's index and re-reads the
// shared one only when that copy says "full" or "empty", which keeps the two
// sides off each other's cache line in the common case.
//
// A view is one side's handle onto the ring: create the ring once, then give
// each side its own view (attach). One thread per side, and the producer-side
// and consumer-side calls must not be mixed up; the views themselves are not
// thread-safe.

#ifndef WEBHMI_BRIDGE_SPSC_RING_H
#define WEBHMI_BRIDGE_SPSC_RING_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>

#include "webhmi/bridge/contract.h"

namespace webhmi {
namespace bridge {

template <typename T> class SpscRing {
    static_assert(std::is_trivially_copyable<T>::value, "slots are copied bytewise");
    static_assert(alignof(T) <= kCacheLine, "slots start on a cache line boundary plus a multiple");

public:
    // An empty view: valid() is false and nothing may be called on it.
    SpscRing() noexcept
        : ctrl_(nullptr), slots_(nullptr), capacity_(0), mask_(0), cached_head_(0), cached_tail_(0),
          high_water_(0) {}

    // Bytes needed for `slots` slots: the control block and the slot area.
    static constexpr std::uint64_t bytes_for(std::uint32_t slots) {
        return ring_bytes(sizeof(T), slots);
    }

    // Lays a new, empty ring out in `memory`. `memory` must be aligned to a
    // cache line and `bytes` at least bytes_for(slots); `slots` a power of two
    // in [kMinRingSlots, kMaxRingSlots]. Call before any other view exists.
    // Returns false, leaving `out` untouched, if any of that does not hold.
    static bool create(void* memory, std::size_t bytes, std::uint32_t slots,
                       SpscRing* out) noexcept {
        if (out == nullptr || !fits(memory, bytes, slots)) {
            return false;
        }
        auto* ctrl = new (memory) RingControl;
        ctrl->head.store(0, std::memory_order_relaxed);
        ctrl->dropped.store(0, std::memory_order_relaxed);
        ctrl->high_water.store(0, std::memory_order_relaxed);
        ctrl->tail.store(0, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        *out = SpscRing(ctrl, slots);
        return true;
    }

    // Opens a view on a ring that already exists, from either side and at any
    // time, including after that side restarted. Besides the checks of create(),
    // refuses a control block whose indices cannot belong to a ring of `slots`.
    static bool attach(void* memory, std::size_t bytes, std::uint32_t slots,
                       SpscRing* out) noexcept {
        if (out == nullptr || !fits(memory, bytes, slots)) {
            return false;
        }
        auto* ctrl               = static_cast<RingControl*>(memory);
        const std::uint32_t head = ctrl->head.load(std::memory_order_acquire);
        const std::uint32_t tail = ctrl->tail.load(std::memory_order_acquire);
        if (head - tail > slots) {
            return false;
        }
        *out = SpscRing(ctrl, slots);
        return true;
    }

    bool valid() const noexcept { return ctrl_ != nullptr; }

    std::uint32_t capacity() const noexcept { return capacity_; }

    // ---- producer side ----------------------------------------------------

    // Queues a copy of `value`; false, and the drop counter incremented, if the
    // ring is full. Wait-free.
    bool try_push(const T& value) noexcept {
        const std::uint32_t head = ctrl_->head.load(std::memory_order_relaxed);
        if (head - cached_tail_ >= capacity_) {
            cached_tail_ = ctrl_->tail.load(std::memory_order_acquire);
            if (head - cached_tail_ >= capacity_) {
                ctrl_->dropped.store(ctrl_->dropped.load(std::memory_order_relaxed) + 1U,
                                     std::memory_order_relaxed);
                return false;
            }
        }
        std::memcpy(&slots_[head & mask_], &value, sizeof(T));
        ctrl_->head.store(head + 1U, std::memory_order_release);

        // The copy of the consumer's index is only ever behind the real one, so
        // it can overstate the occupancy. It is therefore refreshed before a new
        // high-water mark is recorded, which happens rarely.
        std::uint32_t used = head + 1U - cached_tail_;
        if (used > high_water_) {
            cached_tail_ = ctrl_->tail.load(std::memory_order_acquire);
            used         = head + 1U - cached_tail_;
            if (used > high_water_) {
                high_water_ = used;
                ctrl_->high_water.store(used, std::memory_order_relaxed);
            }
        }
        return true;
    }

    // ---- consumer side ----------------------------------------------------

    // Takes the oldest element into `*out`; false if the ring is empty.
    bool try_pop(T* out) noexcept {
        const std::uint32_t tail = ctrl_->tail.load(std::memory_order_relaxed);
        if (tail == cached_head_) {
            cached_head_ = ctrl_->head.load(std::memory_order_acquire);
            if (tail == cached_head_) {
                return false;
            }
        }
        std::memcpy(out, &slots_[tail & mask_], sizeof(T));
        ctrl_->tail.store(tail + 1U, std::memory_order_release);
        return true;
    }

    // ---- either side ------------------------------------------------------

    // Elements queued right now. A snapshot: by the time it is returned the
    // other side may have changed it, but never beyond [0, capacity()].
    std::uint32_t size() const noexcept {
        const std::uint32_t tail = ctrl_->tail.load(std::memory_order_relaxed);
        const std::uint32_t head = ctrl_->head.load(std::memory_order_relaxed);
        const std::uint32_t used = head - tail;
        return used > capacity_ ? capacity_ : used;
    }

    // Pushes refused because the ring was full. Wraps at 2^32.
    std::uint32_t dropped() const noexcept {
        return ctrl_->dropped.load(std::memory_order_relaxed);
    }

    // The most elements the producer has seen queued at once. Sizing evidence:
    // a value near capacity() means drops are close.
    std::uint32_t high_water() const noexcept {
        return ctrl_->high_water.load(std::memory_order_relaxed);
    }

private:
    SpscRing(RingControl* ctrl, std::uint32_t slots) noexcept
        : ctrl_(ctrl), slots_(reinterpret_cast<T*>(reinterpret_cast<unsigned char*>(ctrl) +
                                                   sizeof(RingControl))),
          capacity_(slots), mask_(slots - 1U),
          // The private copies must start from the shared indices, not from
          // zero: a side that attaches to a ring in use would otherwise take
          // an empty slot for a full one.
          cached_head_(ctrl->head.load(std::memory_order_acquire)),
          cached_tail_(ctrl->tail.load(std::memory_order_acquire)),
          high_water_(ctrl->high_water.load(std::memory_order_relaxed)) {}

    static bool fits(const void* memory, std::size_t bytes, std::uint32_t slots) noexcept {
        return memory != nullptr && reinterpret_cast<std::uintptr_t>(memory) % kCacheLine == 0 &&
               valid_ring_slots(slots) && bytes >= bytes_for(slots);
    }

    RingControl* ctrl_;
    T* slots_;
    std::uint32_t capacity_;
    std::uint32_t mask_;
    std::uint32_t cached_head_;  // the consumer's copy of head; stale means "maybe empty"
    std::uint32_t cached_tail_;  // the producer's copy of tail; stale means "maybe full"
    std::uint32_t high_water_;   // the producer's copy of the recorded high-water mark
};

}  // namespace bridge
}  // namespace webhmi

#endif  // WEBHMI_BRIDGE_SPSC_RING_H
