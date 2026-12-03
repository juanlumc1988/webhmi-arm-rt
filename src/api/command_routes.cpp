// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/api/command_routes.h"

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <utility>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/api/routes.h"
#include "webhmi/audit/audit_log.h"
#include "webhmi/bridge/command_channel.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace api {

namespace {

using nlohmann::json;

http::Response refuse(int status, const char* code, const std::string& message) {
    http::Response r = http::Response::error(status, code, message);
    r.set_header("Cache-Control", "no-store");
    if (status == 503) {
        r.set_header("Retry-After", "1");  // both reasons: the same hint, and the document says so
    }
    return r;
}

struct Named {
    const char* name;
    bridge::CommandType type;
};
constexpr Named kTypes[] = {{"nop", bridge::CommandType::kNop},
                            {"set_mode", bridge::CommandType::kSetMode},
                            {"reset_counters", bridge::CommandType::kResetCounters}};

// What the body says, or false with the reason. Strict: two fields at most, a type that is a
// name and an argument that is a whole number, so that nothing is guessed from a number that
// merely looks like one (1.0, "1", true).
bool parse_command(const std::string& body, bridge::CommandType* type, std::int64_t* argument,
                   std::string* why) {
    const json doc = json::parse(body, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        *why = R"(the body must be a JSON object: {"type": ..., "argument": ...})";
        return false;
    }
    for (const auto& item : doc.items()) {
        if (item.key() != "type" && item.key() != "argument") {
            *why = "unknown field '" + item.key().substr(0, 32) + "'";
            return false;
        }
    }
    const auto type_it = doc.find("type");
    if (type_it == doc.end() || !type_it->is_string()) {
        *why = "'type' is needed, and is a string";
        return false;
    }
    const std::string name = type_it->get<std::string>();
    bool known             = false;
    for (const Named& n : kTypes) {
        if (name == n.name) {
            *type = n.type;
            known = true;
        }
    }
    if (!known) {
        *why = "unknown command type (nop, set_mode or reset_counters)";
        return false;
    }
    *argument              = 0;
    const auto argument_it = doc.find("argument");
    if (argument_it != doc.end()) {
        if (argument_it->is_number_unsigned()) {
            const std::uint64_t value = argument_it->get<std::uint64_t>();
            if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                *why = "'argument' is out of range";
                return false;
            }
            *argument = static_cast<std::int64_t>(value);
        } else if (argument_it->is_number_integer()) {
            *argument = argument_it->get<std::int64_t>();
        } else {
            *why = "'argument' is a whole number";
            return false;
        }
    }
    return true;
}

const char* type_name(bridge::CommandType type) {
    for (const Named& n : kTypes) {
        if (n.type == type) {
            return n.name;
        }
    }
    return "?";
}

}  // namespace

bool register_command_routes(http::Router* router, IBridgeReader* reader,
                             IBridgeCommander* commander, const CommandRoutesConfig& config,
                             audit::ICommandSink* audit) {
    const std::uint64_t stale_after_ms = config.stale_after_ms;
    return router->add(
        http::Method::kPost, "/api/v1/commands",
        [reader, commander, audit, stale_after_ms](const http::Request& request) {
            if (request.body.size() > kMaxCommandBody) {
                return refuse(413, "payload_too_large", "a command is a name and a number");
            }
            bridge::CommandType type = bridge::CommandType::kNop;
            std::int64_t argument    = 0;
            std::string why;
            if (!parse_command(request.body, &type, &argument, &why)) {
                return refuse(400, "invalid_command", why);
            }

            audit::CommandAudit record;
            record.user           = request.identity.user;
            record.remote_address = request.remote_address;
            record.type           = type_name(type);
            record.argument       = argument;
            const auto answer     = [&](const char* result, http::Response&& response) {
                record.result = result;
                if (audit != nullptr) {
                    audit->record_command(record);
                }
                return std::move(response);
            };

            // What the contract accepts, with the reason if it does not (the id is not known yet).
            bridge::Command probe               = {};
            probe.id                            = 1;
            probe.type                          = static_cast<std::uint16_t>(type);
            probe.argument                      = argument;
            const bridge::CommandStatus verdict = bridge::validate_command(probe);
            if (verdict != bridge::CommandStatus::kValid) {
                return answer("invalid", refuse(400, "invalid_command",
                                                std::string("not a command the RT side accepts: ") +
                                                    bridge::to_string(verdict)));
            }

            if (!rt_is_current(reader->read(), stale_after_ms)) {
                return answer("rt_unavailable",
                              refuse(503, "rt_unavailable",
                                     "the real-time side is not running, or has not published "
                                     "lately: the command was not queued"));
            }
            const CommandReceipt receipt = commander->send(type, argument);
            record.id                    = receipt.id;
            switch (receipt.outcome) {
            case CommandOutcome::kQueued: {
                http::Response r = http::Response::json(202, json{{"id", receipt.id}}.dump());
                r.set_header("Cache-Control", "no-store");
                return answer("queued", std::move(r));
            }
            case CommandOutcome::kQueueFull: {
                return answer("queue_full",
                              refuse(503, "queue_full",
                                     "the real-time side is not taking commands as fast as they "
                                     "come: try again"));
            }
            case CommandOutcome::kInvalid:
                return answer("invalid", refuse(400, "invalid_command",
                                                "the command was refused before it was queued"));
            case CommandOutcome::kRtUnavailable:
                break;
            }
            return answer("rt_unavailable",
                          refuse(503, "rt_unavailable",
                                 "the real-time side is not running: the command was not queued"));
        });
}

}  // namespace api
}  // namespace webhmi
