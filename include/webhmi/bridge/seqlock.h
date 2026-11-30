// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// A "latest value" snapshot with ONE writer that never waits and any number of
// readers that retry. C++11: shared with the real-time side (docs/adr/0001).
//
// The real-time side is the writer. publish() takes a fixed number of steps
// whatever the readers are doing, so a slow or stalled web process cannot delay
// it. The web side is the reader and pays for that with a retry when it
// collides with a write. Do not use this the other way round, with the RT side
// reading: a reader retries for as long as a writer is mid-write, and a writer
// preempted there would stall it without bound. For web -> RT use TripleBuffer.
//
// The sequence counter is even when the value is stable and odd while a write
// is in progress. A reader accepts a copy only if the counter was even and did
// not change while it copied.
//
// The payload is stored as 32-bit atomic words, accessed with relaxed loads and
// stores, and ordered against the counter with fences. This is the
// construction of Boehm, "Can Seqlocks Get Along With Programming Language
// Memory Models?" (2012). Copying the payload with memcpy instead would be a
// data race in the C++ memory model, undefined behaviour even though it appears
// to work on most hardware. ThreadSanitizer does not model standalone fences,
// which is harmless here only because no payload access is a plain access.
//
// Not demonstrable by a test on x86, whose memory model is already strong: the
// two fences. They are what keeps a weakly ordered ARM core from letting the
// payload accesses drift across the counter, and their placement is argued from
// the paper, not from an experiment.
//
// Limits: the counter wraps at 2^32, so a reader would have to be preempted
// across exactly a multiple of 2^31 publishes to be fooled. The payload size
// must be a multiple of 4.

#ifndef WEBHMI_BRIDGE_SEQLOCK_H
#define WEBHMI_BRIDGE_SEQLOCK_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>

#include "webhmi/bridge/contract.h"

namespace webhmi {
namespace bridge {

template <typename T> class Seqlock {
    static_assert(std::is_trivially_copyable<T>::value, "the payload is copied word by word");
    static_assert(sizeof(T) % sizeof(std::uint32_t) == 0, "the payload is made of 32-bit words");

    static constexpr std::size_t kWords = sizeof(T) / sizeof(std::uint32_t);

public:
    // How many times try_read() tries before giving up.
    static constexpr std::uint32_t kDefaultAttempts = 1000;

    Seqlock() noexcept : ctrl_(nullptr), words_(nullptr) {}

    static constexpr std::uint64_t bytes_for() { return seqlock_bytes(sizeof(T)); }

    // Lays a new snapshot out in `memory`, holding a zeroed payload. `memory`
    // must be aligned to a cache line and `bytes` at least bytes_for(). Call
    // before any other view exists. Returns false, leaving `out` untouched, if
    // the arguments do not fit.
    static bool create(void* memory, std::size_t bytes, Seqlock* out) noexcept {
        if (out == nullptr || !fits(memory, bytes)) {
            return false;
        }
        auto* ctrl = new (memory) SeqlockControl;
        ctrl->sequence.store(0, std::memory_order_relaxed);
        const Seqlock view(ctrl);
        for (std::size_t i = 0; i < kWords; ++i) {
            new (&view.words_[i]) std::atomic<std::uint32_t>;
            view.words_[i].store(0, std::memory_order_relaxed);
        }
        std::atomic_thread_fence(std::memory_order_release);
        *out = view;
        return true;
    }

    // Opens a view on a snapshot that already exists, from either side and at
    // any time. A counter that is odd is accepted: the writer may be mid-write,
    // or may have died in one, and publish() repairs the latter.
    static bool attach(void* memory, std::size_t bytes, Seqlock* out) noexcept {
        if (out == nullptr || !fits(memory, bytes)) {
            return false;
        }
        *out = Seqlock(static_cast<SeqlockControl*>(memory));
        return true;
    }

    bool valid() const noexcept { return ctrl_ != nullptr; }

    // ---- writer: exactly one, and only the writer may call this ------------

    // Replaces the value. Wait-free. If a previous writer died mid-write, the
    // counter is odd; it is left odd for this write and made even by it, so
    // readers are not fooled in between and the snapshot recovers.
    void publish(const T& value) noexcept {
        std::uint32_t words[kWords];
        std::memcpy(words, &value, sizeof(T));

        const std::uint32_t begin = ctrl_->sequence.load(std::memory_order_relaxed) | 1U;
        ctrl_->sequence.store(begin, std::memory_order_relaxed);
        // The odd counter must be visible before any payload word changes.
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t i = 0; i < kWords; ++i) {
            words_[i].store(words[i], std::memory_order_relaxed);
        }
        // The payload must be visible before the counter says it is stable.
        ctrl_->sequence.store(begin + 1U, std::memory_order_release);
    }

    // ---- readers: any number, any thread (each with its own view) ----------

    // Copies the latest value into `*out` and returns true, or returns false
    // and leaves `*out` untouched if it collided with a write on every one of
    // `max_attempts` tries, or the writer is stuck mid-write.
    bool try_read(T* out, std::uint32_t max_attempts = kDefaultAttempts) const noexcept {
        std::uint32_t words[kWords];
        for (std::uint32_t attempt = 0; attempt < max_attempts; ++attempt) {
            const std::uint32_t before = ctrl_->sequence.load(std::memory_order_acquire);
            if ((before & 1U) != 0) {
                continue;  // a write is in progress
            }
            for (std::size_t i = 0; i < kWords; ++i) {
                words[i] = words_[i].load(std::memory_order_relaxed);
            }
            // The payload reads must complete before the counter is read again.
            std::atomic_thread_fence(std::memory_order_acquire);
            if (ctrl_->sequence.load(std::memory_order_relaxed) == before) {
                std::memcpy(out, words, sizeof(T));
                return true;
            }
        }
        return false;
    }

    // How many values have been published (half the counter, which is incremented
    // twice per publish).
    std::uint32_t publish_count() const noexcept {
        return ctrl_->sequence.load(std::memory_order_relaxed) >> 1;
    }

private:
    explicit Seqlock(SeqlockControl* ctrl) noexcept
        : ctrl_(ctrl), words_(reinterpret_cast<std::atomic<std::uint32_t>*>(
                           reinterpret_cast<unsigned char*>(ctrl) + sizeof(SeqlockControl))) {}

    static bool fits(const void* memory, std::size_t bytes) noexcept {
        return memory != nullptr && reinterpret_cast<std::uintptr_t>(memory) % kCacheLine == 0 &&
               bytes >= bytes_for();
    }

    SeqlockControl* ctrl_;
    std::atomic<std::uint32_t>* words_;
};

}  // namespace bridge
}  // namespace webhmi

#endif  // WEBHMI_BRIDGE_SEQLOCK_H
