// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// POST /api/v1/commands (docs/adr/0008, section 8): the one place a command of the page becomes a
// command of the bridge, and so the one place that audits it.
//
//   {"type":"nop|set_mode|reset_counters","argument":N}      role operator (the access table)
//
//   202 {"id":N}                    queued
//   400 invalid_command             not an object of these two fields, or not a command the
//   contract
//                                   accepts (validate_command says why)
//   413 payload_too_large           more than kMaxCommandBody
//   503 queue_full                  the RT side is not taking commands as fast as they come
//   503 rt_unavailable              the RT side is not there, or its status is stale: a command is
//   not
//                                   queued for a process that is not running, since it would be
//                                   carried out whenever it came back
//
// Both 503 carry `Retry-After: 1`.
//
// What came of a command that was queued is read from /status (commands_applied,
// commands_rejected) and from the audit.

#ifndef WEBHMI_API_COMMAND_ROUTES_H
#define WEBHMI_API_COMMAND_ROUTES_H

#include <cstddef>
#include <cstdint>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/audit/audit_log.h"
#include "webhmi/http/router.h"

namespace webhmi {
namespace api {

// A command is a name and a number: more than this is not one.
constexpr std::size_t kMaxCommandBody = 256;

struct CommandRoutesConfig {
    // The same limit as /status: a status older than this is a process that is not running.
    std::uint64_t stale_after_ms = 1000;
};

// Neither `reader`, `commander` nor `audit` is owned; they must outlive the router. A null
// `audit` keeps no record of the commands (the request is still in the record of the requests).
bool register_command_routes(http::Router* router, IBridgeReader* reader,
                             IBridgeCommander* commander, const CommandRoutesConfig& config,
                             audit::ICommandSink* audit);

}  // namespace api
}  // namespace webhmi

#endif  // WEBHMI_API_COMMAND_ROUTES_H
