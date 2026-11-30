// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The web -> RT command channel: what may be asked of the real-time side, how
// it is checked, and the two ends of the queue that carries it. C++11, shared
// with the RT side (docs/adr/0001).
//
// A command is checked twice. The sender (web side) validates before queueing,
// so that a bad request is refused to whoever made it, with a reason, and never
// takes a slot. The receiver (RT side) validates again on taking it out, because
// what arrives through shared memory is not trusted just because the other
// process was supposed to have checked it: a bug there, or a stray write, must
// not become an action on the machine (section 8 of the scope: "strict
// validation of all input before passing it to the RT side").
//
// Neither end can block the other:
//   * send() on a full queue refuses at once, with kFull. The command is not
//     lost silently: the caller is told, and it is counted.
//   * poll() takes exactly one entry per call, valid or not, so a flood of
//     commands, or of invalid ones, cannot make an RT cycle longer than the
//     number of polls it chooses to make.

#ifndef WEBHMI_BRIDGE_COMMAND_CHANNEL_H
#define WEBHMI_BRIDGE_COMMAND_CHANNEL_H

#include <cstdint>
#include <functional>

#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/spsc_ring.h"

namespace webhmi {
namespace bridge {

// What the RT side can be asked to do. This is the reference set; an
// application replaces it with its own, and bumps the contract version.
enum class CommandType : std::uint16_t {
    kNop           = 0,  // does nothing; a liveness probe. Argument must be 0
    kSetMode       = 1,  // argument: the new mode, 0 .. kMaxMode
    kResetCounters = 2,  // clears the RT side's worst-case and overrun counters. Argument must be 0
};

// Reference operating modes, carried in Status::mode.
constexpr std::int64_t kMaxMode = 3;  // 0 idle, 1 run, 2 calibrate, 3 safe

enum class CommandStatus {
    kValid,
    kBadId,            // zero: ids are assigned from 1, so zero was never sent by a sender
    kReservedNotZero,  // a field the contract keeps for later is in use
    kUnknownType,
    kBadArgument,  // out of range for this type
};

// A pure function of the command; the same check runs on both sides.
CommandStatus validate_command(const Command& command);

const char* to_string(CommandStatus status);

enum class SendResult {
    kQueued,
    kInvalid,  // failed validate_command(); never queued
    kFull,     // the ring has no free slot right now; never queued
};

const char* to_string(SendResult result);

// One attempt to send, as seen by the audit hook.
struct AuditRecord {
    Command command;           // as it was built, whether or not it was queued
    CommandStatus validation;  // what validate_command() said
    SendResult result;
};

// The web-side end. One per ring, used from one thread.
class CommandSender {
public:
    using AuditHook = std::function<void(const AuditRecord&)>;
    using Clock     = std::function<std::uint64_t()>;

    struct Counters {
        std::uint64_t queued           = 0;
        std::uint64_t rejected_invalid = 0;
        std::uint64_t rejected_full    = 0;
    };

    // `ring` is the web side's view of the command ring and must outlive the
    // sender. Ids are assigned from `first_id`, upwards, skipping 0 when they
    // wrap. `clock` supplies the time stamped on each command (the bridge's
    // monotonic clock by default; tests inject their own).
    explicit CommandSender(SpscRing<Command>* ring, std::uint32_t first_id = 1,
                           Clock clock = Clock());

    // Called, on the sending thread, for every call to send(), whatever its
    // outcome: that is the audit trail of what the web side asked of the RT
    // side. It must not be slow, because it delays the sender (and only the
    // sender: the RT side cannot be affected by anything done here).
    void set_audit_hook(AuditHook hook);

    // Builds a command, validates it and queues it. If `assigned_id` is not
    // null it receives the id the command was given, also when it was refused.
    //
    // Every call takes the next id, whatever happens to the command, so that
    // each attempt can be told apart in the audit trail. The ids of the commands
    // that do get through therefore increase strictly but may have gaps: a retry
    // after kFull is a new request, with a new id.
    SendResult send(CommandType type, std::int64_t argument, std::uint32_t* assigned_id = nullptr);

    const Counters& counters() const { return counters_; }

private:
    SpscRing<Command>* ring_;
    std::uint32_t next_id_;
    Clock clock_;
    AuditHook audit_;
    Counters counters_;
};

enum class PollResult {
    kEmpty,     // nothing was waiting
    kCommand,   // one valid command, in the output
    kRejected,  // one entry was taken, failed validation, and was dropped
};

// The RT-side end. One per ring, used from one thread. Allocates nothing and
// never blocks.
class CommandReceiver {
public:
    explicit CommandReceiver(SpscRing<Command>* ring) noexcept : ring_(ring) {}

    // Takes the oldest entry. A valid one is copied to `*out` and counted; an
    // invalid one is dropped and counted, and `*out` is not written, so no
    // caller can act on it by mistake.
    PollResult poll(Command* out) noexcept {
        Command entry;
        if (!ring_->try_pop(&entry)) {
            return PollResult::kEmpty;
        }
        const CommandStatus verdict = validate_command(entry);
        if (verdict != CommandStatus::kValid) {
            ++rejected_;
            last_rejection_ = verdict;
            return PollResult::kRejected;
        }
        ++received_;
        *out = entry;
        return PollResult::kCommand;
    }

    std::uint64_t received() const noexcept { return received_; }
    std::uint64_t rejected() const noexcept { return rejected_; }

    // Why the last rejected entry was rejected; kValid if none has been.
    CommandStatus last_rejection() const noexcept { return last_rejection_; }

private:
    SpscRing<Command>* ring_;
    std::uint64_t received_       = 0;
    std::uint64_t rejected_       = 0;
    CommandStatus last_rejection_ = CommandStatus::kValid;
};

}  // namespace bridge
}  // namespace webhmi

#endif  // WEBHMI_BRIDGE_COMMAND_CHANNEL_H
