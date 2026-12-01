// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The shared-memory region that connects the RT process and the web process: a
// POSIX shm object (shm_open + mmap) holding a RegionHeader and the four
// channels of the data contract. C++11 (docs/adr/0001).
//
// Either side can create the region and either can attach, and either can
// restart while the other keeps running:
//
//   * attach() can wait, up to a limit, for the region to exist and for its
//     creator to finish initialising it, so the start-up order of the two
//     processes does not matter. It never reads a region whose magic has not
//     been published.
//   * create() can adopt a region that is already there, valid and of the same
//     shape, instead of failing. A process restarted by a watchdog then picks
//     up where the old one left off, and the process on the other side keeps
//     its mapping and its data.
//
// Everything a channel needs to survive a restart is in the shared memory (see
// contract.h), so there is nothing to hand over beyond the name.
//
// Access control is the permission bits of the shm object, set explicitly with
// fchmod so that the creating process's umask cannot silently widen or narrow
// them. The default, 0600, is right for two processes of one user. If the RT
// and web processes run as different users, create the region with group
// access (0660) and a group both belong to.
//
// An SharedRegion owns its mapping and unmaps it on destruction. Whether it
// also unlinks the name is the caller's choice (unlink_on_close): unlinking
// does not disturb a process that already has the region mapped, it only stops
// new ones from finding it.

#ifndef WEBHMI_BRIDGE_SHM_REGION_H
#define WEBHMI_BRIDGE_SHM_REGION_H

#include <cstddef>
#include <cstdint>

#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/seqlock.h"
#include "webhmi/bridge/spsc_ring.h"
#include "webhmi/bridge/triple_buffer.h"

namespace webhmi {
namespace bridge {

enum class OpenStatus {
    kOk,
    kBadName,         // not of the form "/name" with a safe set of characters
    kBadParams,       // ring sizes the contract does not allow
    kAlreadyExists,   // create(): the name is taken and the policy is kFail
    kNotFound,        // attach(): no such region (after any wait)
    kNotReady,        // attach(): it exists but its creator has not finished
    kInvalidRegion,   // validate_header() refused it; see OpenResult::header_status
    kLayoutMismatch,  // create() with kAdopt: valid, but not the requested shape
    kSystemError,     // a system call failed; see OpenResult::error_number
};

struct OpenResult {
    OpenStatus status          = OpenStatus::kOk;
    int error_number           = 0;                  // errno, for kSystemError
    HeaderStatus header_status = HeaderStatus::kOk;  // for kInvalidRegion

    bool ok() const { return status == OpenStatus::kOk; }
};

const char* to_string(OpenStatus status);

// What create() does when the name is already taken.
enum class ExistingPolicy {
    kFail,   // report kAlreadyExists
    kAdopt,  // use it if it is valid and has exactly the requested layout
};

struct CreateOptions {
    LayoutParams layout;
    unsigned mode              = 0600;  // permission bits, applied with fchmod
    int group_id               = -1;    // fchown to this group if not -1
    ExistingPolicy on_existing = ExistingPolicy::kFail;
    bool unlink_on_close       = true;
};

class SharedRegion {
public:
    SharedRegion() noexcept;
    ~SharedRegion();

    SharedRegion(const SharedRegion&)            = delete;
    SharedRegion& operator=(const SharedRegion&) = delete;
    SharedRegion(SharedRegion&& other) noexcept;
    SharedRegion& operator=(SharedRegion&& other) noexcept;

    // Creates the region `name` ("/webhmi", one slash, then letters, digits,
    // '.', '_' or '-', at most 48 characters) and initialises every channel,
    // publishing the magic last. On any failure nothing is left behind and
    // `*out` is untouched.
    static OpenResult create(const char* name, const CreateOptions& options, SharedRegion* out);

    // Maps an existing region and checks it against the contract. If it does
    // not exist yet, or is not ready, waits up to `wait_ms` milliseconds for it
    // (0 = do not wait) before reporting kNotFound or kNotReady.
    static OpenResult attach(const char* name, SharedRegion* out, std::uint32_t wait_ms = 0);

    // Whether `name` is one create() and attach() would take: so that a
    // configuration can be refused at start-up, not found "missing" for ever.
    static bool valid_name(const char* name);

    // Removes the name; processes that already mapped the region keep it.
    // Returns false and sets errno if there was nothing to remove.
    static bool unlink(const char* name);

    bool valid() const noexcept { return base_ != nullptr; }

    // The channels. Which side may call which function is in contract.h:
    // telemetry and status are written by the RT side and read by the web side;
    // commands and setpoints the other way round.
    SpscRing<TelemetryEvent>& telemetry() noexcept { return telemetry_; }
    SpscRing<Command>& commands() noexcept { return commands_; }
    Seqlock<Status>& status() noexcept { return status_; }
    TripleBuffer<Setpoints>& setpoints() noexcept { return setpoints_; }

    // Backs every page of the mapping with memory, writable, so that none is
    // touched for the first time on the real-time path. Without it, the first
    // push into each fresh page of a ring costs a page fault, tens of
    // microseconds (section 7.2 of the scope asks for exactly this). It changes
    // no byte of the region, so it is safe on one that is in use.
    //
    // kAuto asks the kernel to do it (madvise MADV_POPULATE_WRITE, Linux 5.14
    // and later), which touches nothing; if the kernel does not know the advice,
    // as on an older BSP, it falls back to kTouch. kTouch writes to each page a
    // word it has just read, with a compare-exchange. It must be a
    // compare-exchange: an atomic add of zero looks the same but Clang turns it
    // into a plain load, which maps the page read-only and leaves the first real
    // write to fault. Call it once, before the loop starts.
    enum class PrefaultMethod { kAuto, kTouch };
    void prefault(PrefaultMethod method = PrefaultMethod::kAuto) noexcept;

    const RegionHeader& header() const noexcept { return *static_cast<const RegionHeader*>(base_); }
    std::size_t bytes() const noexcept { return bytes_; }

private:
    void release() noexcept;
    // Builds the typed views over the mapping; false if any channel refuses.
    bool open_channels() noexcept;

    static OpenResult attach_once(const char* name, SharedRegion* out);

    void* base_           = nullptr;
    std::size_t bytes_    = 0;
    bool unlink_on_close_ = false;
    char name_[64]        = {};

    SpscRing<TelemetryEvent> telemetry_;
    SpscRing<Command> commands_;
    Seqlock<Status> status_;
    TripleBuffer<Setpoints> setpoints_;
};

}  // namespace bridge
}  // namespace webhmi

#endif  // WEBHMI_BRIDGE_SHM_REGION_H
