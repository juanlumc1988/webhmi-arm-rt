// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/bridge/command_channel.h"

#include <cstdint>
#include <utility>

#include "webhmi/bridge/clock.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/spsc_ring.h"

namespace webhmi {
namespace bridge {

CommandStatus validate_command(const Command& command) {
    if (command.id == 0) {
        return CommandStatus::kBadId;
    }
    if (command.reserved != 0) {
        return CommandStatus::kReservedNotZero;
    }
    switch (static_cast<CommandType>(command.type)) {
    case CommandType::kNop:
    case CommandType::kResetCounters:
        return command.argument == 0 ? CommandStatus::kValid : CommandStatus::kBadArgument;
    case CommandType::kSetMode:
        return command.argument >= 0 && command.argument <= kMaxMode ? CommandStatus::kValid
                                                                     : CommandStatus::kBadArgument;
    }
    return CommandStatus::kUnknownType;
}

const char* to_string(CommandStatus status) {
    switch (status) {
    case CommandStatus::kValid:
        return "valid";
    case CommandStatus::kBadId:
        return "bad id";
    case CommandStatus::kReservedNotZero:
        return "reserved field not zero";
    case CommandStatus::kUnknownType:
        return "unknown command type";
    case CommandStatus::kBadArgument:
        return "argument out of range";
    }
    return "unknown";
}

const char* to_string(SendResult result) {
    switch (result) {
    case SendResult::kQueued:
        return "queued";
    case SendResult::kInvalid:
        return "invalid";
    case SendResult::kFull:
        return "queue full";
    }
    return "unknown";
}

CommandSender::CommandSender(SpscRing<Command>* ring, std::uint32_t first_id, Clock clock)
    : ring_(ring), next_id_(first_id == 0 ? 1U : first_id), clock_(std::move(clock)) {}

void CommandSender::set_audit_hook(AuditHook hook) {
    audit_ = std::move(hook);
}

SendResult CommandSender::send(CommandType type, std::int64_t argument,
                               std::uint32_t* assigned_id) {
    Command command;
    command.timestamp_ns = clock_ ? clock_() : monotonic_ns();
    command.argument     = argument;
    command.id           = next_id_;
    command.type         = static_cast<std::uint16_t>(type);
    command.reserved     = 0;

    // Ids are never zero, which is what the receiver relies on to tell "a
    // command from a sender" from "a slot that was never written".
    ++next_id_;
    if (next_id_ == 0) {
        next_id_ = 1;
    }
    if (assigned_id != nullptr) {
        *assigned_id = command.id;
    }

    const CommandStatus validation = validate_command(command);
    SendResult result              = SendResult::kQueued;
    if (validation != CommandStatus::kValid) {
        result = SendResult::kInvalid;
        ++counters_.rejected_invalid;
    } else if (!ring_->try_push(command)) {
        result = SendResult::kFull;
        ++counters_.rejected_full;
    } else {
        ++counters_.queued;
    }

    if (audit_) {
        AuditRecord record;
        record.command    = command;
        record.validation = validation;
        record.result     = result;
        audit_(record);
    }
    return result;
}

}  // namespace bridge
}  // namespace webhmi
