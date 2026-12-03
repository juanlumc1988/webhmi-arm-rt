// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The clients of the telemetry (E4.3, docs/adr/0007): the handler of the WebSocket endpoint and the
// sink of the pump. It knows the connections that are open, gives each frame to every one of them,
// answers what a client says (protocol.h), and decides what to do with one that does not keep up.
//
// A frame is given to a connection with send_latest(): what a connection holds for a client that
// is not taking frames is one, the latest, whatever the client does, and nobody else is slowed
// down by it, because each connection is written by its own thread. When a send replaces a frame
// that had not been written, the client is not keeping up. It is then dropped from the stream for
// as long as it is (the default: it gets the latest when it can take it), or, if the policy says
// so, disconnected once it has been unable to take frames for slow_client_ms.
//
// Everything is counted, so that a client that is not keeping up, and what was done about it,
// can be seen (the counters; and per connection, its own).

#ifndef WEBHMI_TELEMETRY_HUB_H
#define WEBHMI_TELEMETRY_HUB_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "webhmi/http/types.h"
#include "webhmi/http/websocket.h"
#include "webhmi/telemetry/pump.h"

namespace webhmi {
namespace telemetry {

// What is done with a client that cannot take the frames.
enum class SlowClientPolicy {
    kDrop,        // its frames are replaced by newer ones, and counted, for as long as it is slow
    kDisconnect,  // and, past slow_client_ms, its connection is closed with 1013
};

struct HubOptions {
    SlowClientPolicy slow_client = SlowClientPolicy::kDrop;

    // How long a client may go without being able to take a frame (each frame replacing one that
    // was not written) before it counts as slow.
    std::uint32_t slow_client_ms = 5000;

    // The sessions of the connections (docs/adr/0008): a connection belongs to the session it was
    // admitted under and ends with it, closed with 1008 "session ended". Both null: connections
    // are not tied to one (there is no login).
    //   session_alive: whether a session lives, asked about every connection each
    //                  session_check_ms, from the pump's thread; a connection with no session
    //                  (0) is not alive when this is set
    //   session_touch: a ping from the client counts as use of the session, which keeps it from
    //                  idling out while the page only watches; false: the session is gone
    std::function<bool(std::uint64_t session)> session_alive;
    std::function<bool(std::uint64_t session)> session_touch;
    std::uint32_t session_check_ms = 1000;
};

struct HubCounters {
    std::uint32_t connections      = 0;  // open now
    std::uint64_t opened           = 0;
    std::uint64_t closed           = 0;
    std::uint64_t frames_queued    = 0;  // given to a connection that was keeping up
    std::uint64_t frames_replaced  = 0;  // given to a connection, replacing one it had not written
    std::uint64_t frames_refused   = 0;  // a frame too large for a connection to carry
    std::uint64_t slow_episodes    = 0;  // times a client went past slow_client_ms
    std::uint64_t slow_disconnects = 0;  // of those, the ones that were disconnected
    std::uint64_t client_messages  = 0;  // received
    std::uint64_t client_errors    = 0;  // of them, the ones the protocol refused
    std::uint64_t session_ended    = 0;  // connections closed because their session ended
};

// One open connection, as the counters of the hub see it.
struct HubConnectionInfo {
    std::uint64_t id = 0;
    std::string remote_address;
    http::WsConnectionStats stats;
    bool slow = false;  // past slow_client_ms right now
};

class Hub final : public http::IWsHandler, public IFrameSink {
public:
    using Admit = std::function<http::WsAdmission(const http::Request&)>;
    using Clock = std::function<std::chrono::steady_clock::time_point()>;

    // `admit` decides on each upgrade (the application's chain of middleware: who may connect); a
    // null one admits all. `clock` is for tests.
    explicit Hub(const HubOptions& options, Admit admit = Admit(), Clock clock = Clock());

    // ---- http::IWsHandler
    http::WsAdmission admit(const http::Request& request) override;
    void on_open(const std::shared_ptr<http::IWsConnection>& connection) override;
    void on_text(http::IWsConnection& connection, std::string_view text) override;
    void on_close(http::IWsConnection& connection, std::uint16_t code,
                  std::string_view reason) override;

    // ---- IFrameSink
    bool has_listeners() const override { return open_.load() > 0; }
    void publish(const std::string& frame) override;
    void on_tick() override;

    HubCounters counters() const;
    std::vector<HubConnectionInfo> connections() const;

private:
    struct Entry {
        std::shared_ptr<http::IWsConnection> connection;
        bool replacing = false;  // the last frame replaced one that was not written
        std::chrono::steady_clock::time_point replacing_since;
        bool slow    = false;
        bool dropped = false;  // it was told to close for being slow
    };

    bool note_frame(Entry* entry, http::WsSend result, std::chrono::steady_clock::time_point now);
    // Marks the connection as ended with its session, once. True if this call did.
    bool mark_session_ended(std::uint64_t connection_id);

    const HubOptions options_;
    const Admit admit_;
    const Clock clock_;

    std::atomic<std::uint32_t> open_{0};
    mutable std::mutex mutex_;
    std::map<std::uint64_t, Entry> entries_;  // by id: a fixed order
    HubCounters counters_;
    bool swept_ = false;  // under mutex_
    std::chrono::steady_clock::time_point swept_at_;
};

}  // namespace telemetry
}  // namespace webhmi

#endif  // WEBHMI_TELEMETRY_HUB_H
