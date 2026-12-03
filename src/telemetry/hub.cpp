// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/telemetry/hub.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"
#include "webhmi/telemetry/protocol.h"

namespace webhmi {
namespace telemetry {

Hub::Hub(HubOptions options, Admit admit, Clock clock)
    : options_(std::move(options)), admit_(std::move(admit)),
      clock_(clock ? std::move(clock) : Clock([] { return std::chrono::steady_clock::now(); })) {}

http::WsAdmission Hub::admit(const http::Request& request) {
    return admit_ ? admit_(request) : http::WsAdmission::accepted();
}

void Hub::on_open(const std::shared_ptr<http::IWsConnection>& connection) {
    const std::lock_guard<std::mutex> lock(mutex_);
    Entry entry;
    entry.connection           = connection;
    entries_[connection->id()] = std::move(entry);
    ++counters_.opened;
    open_.store(static_cast<std::uint32_t>(entries_.size()));
}

void Hub::on_close(http::IWsConnection& connection, std::uint16_t /*code*/,
                   std::string_view /*reason*/) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (entries_.erase(connection.id()) > 0) {
        ++counters_.closed;
    }
    open_.store(static_cast<std::uint32_t>(entries_.size()));
}

void Hub::on_text(http::IWsConnection& connection, std::string_view text) {
    const ClientMessage message = parse_client_message(text);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++counters_.client_messages;
        if (message.kind != ClientMessageKind::kPing) {
            ++counters_.client_errors;
        }
    }
    switch (message.kind) {
    case ClientMessageKind::kPing:
        if (options_.session_touch && !options_.session_touch(connection.session())) {
            if (mark_session_ended(connection.id())) {
                connection.close(http::ws_close::kPolicyViolation, "session ended");
            }
            break;
        }
        connection.send(make_pong(message.detail));
        break;
    case ClientMessageKind::kUnknownType:
        // A message of this version that this server does not know: said, and the connection stays,
        // so that a newer client can ask for what an older server does not have and carry on.
        connection.send(make_error("unknown_type", message.detail, false));
        break;
    case ClientMessageKind::kBadJson:
        connection.send(make_error("bad_json", message.detail, false));
        connection.close(http::ws_close::kInvalidPayload, "not valid JSON");
        break;
    case ClientMessageKind::kBadShape:
        connection.send(make_error("bad_message", message.detail, false));
        connection.close(http::ws_close::kPolicyViolation, "not a message of the protocol");
        break;
    case ClientMessageKind::kUnsupportedVersion:
        connection.send(make_error("unsupported_version", message.detail, true));
        connection.close(http::ws_close::kPolicyViolation, "unsupported version");
        break;
    }
}

void Hub::publish(const std::string& frame) {
    const auto now = clock_();
    std::vector<std::shared_ptr<http::IWsConnection>> to_close;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (auto& entry : entries_) {
            Entry& e = entry.second;
            if (e.dropped) {
                continue;  // it has been told to close: nothing more is given to it
            }
            if (note_frame(&e, e.connection->send_latest(frame), now)) {
                to_close.push_back(e.connection);
            }
        }
    }
    // Outside the lock: closing a connection may end it at once (the in-memory server does), and
    // its on_close takes the lock.
    for (const std::shared_ptr<http::IWsConnection>& connection : to_close) {
        connection->close(http::ws_close::kTryAgainLater, "too slow");
    }
}

// Under mutex_. True if the client is to be disconnected, which the caller does once it has let go
// of the lock.
bool Hub::note_frame(Entry* entry, http::WsSend result, std::chrono::steady_clock::time_point now) {
    bool disconnect = false;
    switch (result) {
    case http::WsSend::kQueued:
        ++counters_.frames_queued;
        entry->replacing = false;  // what it had was written: it is keeping up
        entry->slow      = false;
        break;
    case http::WsSend::kReplaced:
        ++counters_.frames_replaced;
        if (!entry->replacing) {
            entry->replacing       = true;
            entry->replacing_since = now;
        }
        if (!entry->slow &&
            now - entry->replacing_since >= std::chrono::milliseconds(options_.slow_client_ms)) {
            entry->slow = true;
            ++counters_.slow_episodes;
            if (options_.slow_client == SlowClientPolicy::kDisconnect) {
                entry->dropped = true;
                ++counters_.slow_disconnects;
                disconnect = true;
            }
        }
        break;
    case http::WsSend::kFull:
    case http::WsSend::kTooLarge:
        ++counters_.frames_refused;
        break;
    case http::WsSend::kClosed:
        break;  // it ended: its on_close is on the way
    }
    return disconnect;
}

bool Hub::mark_session_ended(std::uint64_t connection_id) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(connection_id);
    if (it == entries_.end() || it->second.dropped) {
        return false;
    }
    it->second.dropped = true;  // nothing more is given to it
    ++counters_.session_ended;
    return true;
}

void Hub::on_tick() {
    if (!options_.session_alive) {
        return;
    }
    const auto now = clock_();
    std::vector<std::shared_ptr<http::IWsConnection>> to_ask;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (swept_ && now - swept_at_ < std::chrono::milliseconds(options_.session_check_ms)) {
            return;
        }
        swept_    = true;
        swept_at_ = now;
        for (const auto& entry : entries_) {
            if (!entry.second.dropped) {
                to_ask.push_back(entry.second.connection);
            }
        }
    }
    // Outside the lock: the sessions have their own, and closing may end the connection at once.
    for (const std::shared_ptr<http::IWsConnection>& connection : to_ask) {
        const std::uint64_t session = connection->session();
        if ((session == 0 || !options_.session_alive(session)) &&
            mark_session_ended(connection->id())) {
            connection->close(http::ws_close::kPolicyViolation, "session ended");
        }
    }
}

HubCounters Hub::counters() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    HubCounters c = counters_;
    c.connections = static_cast<std::uint32_t>(entries_.size());
    return c;
}

std::vector<HubConnectionInfo> Hub::connections() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::vector<HubConnectionInfo> out;
    out.reserve(entries_.size());
    for (const auto& entry : entries_) {
        HubConnectionInfo info;
        info.id             = entry.first;
        info.remote_address = entry.second.connection->remote_address();
        info.stats          = entry.second.connection->stats();
        info.slow           = entry.second.slow;
        out.push_back(std::move(info));
    }
    return out;
}

}  // namespace telemetry
}  // namespace webhmi
