// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What every implementation of the WebSocket layer shares (docs/adr/0007), so that the adapter of
// a library and the in-memory fake keep the same promises because they are the same code:
//
//   WsOutbox  the bounded queue of what is to be written to one connection, with the semantics of
//             send() and send_latest(), the counters of the connection, and the end of it.
//   WsGate    how many connections are open against the most that are admitted, the ids, and the
//             counters of the server.

#ifndef WEBHMI_HTTP_WS_SUPPORT_H
#define WEBHMI_HTTP_WS_SUPPORT_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>

#include "webhmi/http/websocket.h"

namespace webhmi {
namespace http {

// The messages waiting to be written to one connection. Thread-safe: any thread pushes, the
// connection's own thread pops.
class WsOutbox {
public:
    struct Limits {
        // The largest message that is queued; a larger one is kTooLarge.
        std::size_t max_message_bytes = std::size_t{64} * 1024;
        // The bytes held at once. At least max_message_bytes, or a message of that size could never
        // be queued.
        std::size_t max_queue_bytes = std::size_t{256} * 1024;
    };

    explicit WsOutbox(Limits limits);

    // Appends. kQueued, kFull (the queue's bytes would pass the limit), kTooLarge or kClosed.
    WsSend push(std::string_view text);

    // Takes the place of the pending message that an earlier push_latest() queued and that has not
    // been popped: kReplaced, and it keeps that message's place in the order. Otherwise appends it
    // as a push() does, with the same answers.
    WsSend push_latest(std::string_view text);

    // The next message to write, if there is one. Messages queued before close() are still given.
    bool pop(std::string* out);

    // From now on every push answers kClosed. What is queued stays to be popped.
    void close();
    bool closed() const;

    // For the connection's thread to say what it did.
    void note_sent(std::size_t bytes);
    void note_received();

    std::size_t queued_bytes() const;
    WsConnectionStats stats() const;

private:
    struct Entry {
        std::string text;
        bool latest;
    };

    WsSend admit_size(std::size_t size, std::size_t freed) const;  // under mutex_
    WsSend refuse(WsSend why);                                     // under mutex_

    const Limits limits_;
    mutable std::mutex mutex_;
    std::deque<Entry> queue_;
    std::size_t bytes_ = 0;
    bool closed_       = false;
    WsConnectionStats stats_;
};

// Whether `text` is valid UTF-8 (RFC 3629): no overlong forms, no surrogates, nothing above
// U+10FFFF. A text message of WebSocket has to be (RFC 6455 section 5.6).
bool is_valid_utf8(std::string_view text);

// The admission of connections, and the counters of the server that owns them.
class WsGate {
public:
    // `max_open` connections at once; 0 admits none.
    explicit WsGate(std::uint32_t max_open);

    // Takes a place. False if `max_open` connections are open already, and then nothing is held.
    bool enter();
    // Gives it back, for a connection that ended.
    void leave();

    // Whether it is full now. Only advice (a connection may come or go the next instant): to refuse
    // an upgrade early, with an answer, before taking the place with enter() for real.
    bool full() const;

    // Unique and increasing, starting at 1.
    std::uint64_t next_id();

    void note_refused_by_cap();
    void note_refused_by_app();

    WsServerStats stats() const;

private:
    const std::uint32_t max_open_;
    std::atomic<std::uint32_t> open_{0};
    std::atomic<std::uint64_t> next_id_{1};
    std::atomic<std::uint64_t> accepted_{0};
    std::atomic<std::uint64_t> refused_by_cap_{0};
    std::atomic<std::uint64_t> refused_by_app_{0};
    std::atomic<std::uint64_t> closed_{0};
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_WS_SUPPORT_H
