// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What the application needs from a WebSocket server, as events and a handle, and no more
// (docs/adr/0007). A handler is told that a connection opened, that a text message arrived and that
// the connection ended; it answers through the connection, whose sends never block the caller, so
// that one thread (the telemetry pump) can feed all the connections and a client that does not read
// costs nobody else any time.
//
// Which library does the work is not visible here. The adapter of cpp-httplib serves a connection
// on the thread of the pool that took its upgrade; an adapter over a single event loop would queue
// the same sends and write them when the socket is writable. Both fit this interface.
//
// The guarantees, which every adapter and the fake keep (tests/unit/test_ws_contract.cpp):
//
//   * For one connection: on_open, then on_text for each message in the order received, then
//     on_close exactly once, whatever ended it (the peer, a limit, an error, the handler's own
//     close(), or the server stopping). Those calls are not concurrent with one another.
//   * Different connections are served concurrently, and a handler must not block them.
//   * Nothing is called after on_close, and a connection that is still referenced afterwards
//   answers
//     kClosed to a send.

#ifndef WEBHMI_HTTP_WEBSOCKET_H
#define WEBHMI_HTTP_WEBSOCKET_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

// Close codes (RFC 6455 section 7.4, and 1013 of the IANA registry) the application uses or sees.
namespace ws_close {
constexpr std::uint16_t kNormal          = 1000;
constexpr std::uint16_t kGoingAway       = 1001;  // the server stopped, or the page was left
constexpr std::uint16_t kProtocolError   = 1002;
constexpr std::uint16_t kUnsupportedData = 1003;  // a binary message: only text is spoken
constexpr std::uint16_t kAbnormal        = 1006;  // never sent: reported when no Close was received
constexpr std::uint16_t kInvalidPayload  = 1007;  // not valid UTF-8, or not valid JSON
constexpr std::uint16_t kPolicyViolation = 1008;
constexpr std::uint16_t kTooBig          = 1009;
constexpr std::uint16_t kInternalError   = 1011;
constexpr std::uint16_t kTryAgainLater   = 1013;
}  // namespace ws_close

// What became of a message handed to a connection.
enum class WsSend {
    kQueued,    // it will be written, in order, when the connection's thread comes round
    kReplaced,  // send_latest(): it took the place of one that had not been written: the client
                // is not keeping up
    kFull,      // the queue has no room for it: it was not queued
    kTooLarge,  // it is larger than a message of this connection may be: it was not queued
    kClosed,    // the connection has ended, or is ending
};

// What a connection has done, readable from any thread.
struct WsConnectionStats {
    std::uint64_t messages_sent     = 0;  // written to the peer
    std::uint64_t bytes_sent        = 0;
    std::uint64_t messages_replaced = 0;  // by send_latest(), before they were written
    std::uint64_t messages_refused  = 0;  // kFull or kTooLarge
    std::uint64_t messages_received = 0;
    std::size_t queued_bytes        = 0;  // waiting to be written
};

// A connection, as the application holds it. Safe to use from any thread and to keep after the
// connection has ended (it then refuses).
class IWsConnection {
public:
    IWsConnection()                                = default;
    IWsConnection(const IWsConnection&)            = delete;
    IWsConnection& operator=(const IWsConnection&) = delete;
    virtual ~IWsConnection()                       = default;

    // Unique in the life of the process, and never reused.
    virtual std::uint64_t id() const           = 0;
    virtual std::string remote_address() const = 0;

    // The session this connection was admitted under (WsAdmission::session); 0 if none.
    virtual std::uint64_t session() const = 0;

    // True until the connection ends or close() is called.
    virtual bool open() const = 0;

    // Queues a text message, to be written in order. Never blocks.
    virtual WsSend send(std::string_view text) = 0;

    // Queues a text message that takes the place of the last one given to send_latest() that has
    // not been written yet, if there is one: for a stream whose reader wants the present and not
    // the history, so that what is held for a slow client is one message, whatever it does. Never
    // blocks.
    virtual WsSend send_latest(std::string_view text) = 0;

    // Ends the connection: what is queued is written first, then a Close with `code` and `reason`
    // (at most 123 bytes) is sent, and on_close follows. Never blocks, and may be called more than
    // once (the first counts).
    virtual void close(std::uint16_t code, std::string_view reason) = 0;

    virtual WsConnectionStats stats() const = 0;
};

// The answer to an upgrade request: accept it, or the response to give instead of the upgrade.
struct WsAdmission {
    bool accept = false;
    Response refusal;  // used if !accept: 401, 403, 503 ...

    // The session the client was admitted under (0: none, there is no login). The connection is
    // that session's, and ends with it: the handler asks the connection.
    std::uint64_t session = 0;

    static WsAdmission accepted(std::uint64_t session = 0) {
        WsAdmission a;
        a.accept  = true;
        a.session = session;
        return a;
    }
    static WsAdmission refused(Response response) {
        WsAdmission a;
        a.refusal = std::move(response);
        return a;
    }
};

class IWsHandler {
public:
    IWsHandler()                             = default;
    IWsHandler(const IWsHandler&)            = delete;
    IWsHandler& operator=(const IWsHandler&) = delete;
    virtual ~IWsHandler()                    = default;

    // The upgrade request, before the protocol is switched: the place to refuse it as any request
    // would be (authentication, limits). May be called from several threads at once.
    virtual WsAdmission admit(const Request& request) = 0;

    // The connection is open. `connection` may be kept and used from other threads.
    virtual void on_open(const std::shared_ptr<IWsConnection>& connection) = 0;

    // A text message from the client (valid UTF-8).
    virtual void on_text(IWsConnection& connection, std::string_view text) = 0;

    // The connection has ended. `code` is the peer's if it sent one, or ours, or kAbnormal if the
    // connection was lost with none, and kGoingAway if the server was stopping.
    virtual void on_close(IWsConnection& connection, std::uint16_t code,
                          std::string_view reason) = 0;
};

// The server's own view of its WebSocket connections.
struct WsServerStats {
    std::uint32_t open           = 0;  // connections now
    std::uint64_t accepted       = 0;  // upgrades that became connections
    std::uint64_t refused_by_cap = 0;  // upgrades answered 503 because max_websockets were open
    std::uint64_t refused_by_app = 0;  // upgrades the handler's admit() refused
    std::uint64_t closed         = 0;  // connections that ended
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_WEBSOCKET_H
