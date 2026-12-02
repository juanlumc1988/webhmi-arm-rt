// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/ws_support.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "webhmi/http/websocket.h"

namespace webhmi {
namespace http {

namespace {

// A message that fits a message but not the queue could never be queued: the queue is at least as
// big as the largest message.
WsOutbox::Limits normalized(WsOutbox::Limits limits) {
    limits.max_queue_bytes = std::max(limits.max_queue_bytes, limits.max_message_bytes);
    return limits;
}

}  // namespace

WsOutbox::WsOutbox(Limits limits) : limits_(normalized(limits)) {}

WsSend WsOutbox::refuse(WsSend why) {
    ++stats_.messages_refused;
    return why;
}

// Whether a message of `size` bytes fits, once `freed` bytes of the queue are given up.
WsSend WsOutbox::admit_size(std::size_t size, std::size_t freed) const {
    if (size > limits_.max_message_bytes) {
        return WsSend::kTooLarge;
    }
    if (bytes_ - freed + size > limits_.max_queue_bytes) {
        return WsSend::kFull;
    }
    return WsSend::kQueued;
}

WsSend WsOutbox::push(std::string_view text) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (closed_) {
        return WsSend::kClosed;
    }
    const WsSend fits = admit_size(text.size(), 0);
    if (fits != WsSend::kQueued) {
        return refuse(fits);
    }
    queue_.push_back(Entry{std::string(text), false});
    bytes_ += text.size();
    return WsSend::kQueued;
}

WsSend WsOutbox::push_latest(std::string_view text) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (closed_) {
        return WsSend::kClosed;
    }
    const auto pending =
        std::find_if(queue_.begin(), queue_.end(), [](const Entry& entry) { return entry.latest; });
    if (pending == queue_.end()) {
        const WsSend fits = admit_size(text.size(), 0);
        if (fits != WsSend::kQueued) {
            return refuse(fits);
        }
        queue_.push_back(Entry{std::string(text), true});
        bytes_ += text.size();
        return WsSend::kQueued;
    }
    const WsSend fits = admit_size(text.size(), pending->text.size());
    if (fits != WsSend::kQueued) {
        return refuse(fits);  // what was pending stays pending
    }
    bytes_ = bytes_ - pending->text.size() + text.size();
    pending->text.assign(text.data(), text.size());
    ++stats_.messages_replaced;
    return WsSend::kReplaced;
}

bool WsOutbox::pop(std::string* out) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) {
        return false;
    }
    *out = std::move(queue_.front().text);
    bytes_ -= out->size();
    queue_.pop_front();
    return true;
}

void WsOutbox::close() {
    const std::lock_guard<std::mutex> lock(mutex_);
    closed_ = true;
}

bool WsOutbox::closed() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return closed_;
}

void WsOutbox::note_sent(std::size_t bytes) {
    const std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.messages_sent;
    stats_.bytes_sent += bytes;
}

void WsOutbox::note_received() {
    const std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.messages_received;
}

std::size_t WsOutbox::queued_bytes() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return bytes_;
}

WsConnectionStats WsOutbox::stats() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    WsConnectionStats s = stats_;
    s.queued_bytes      = bytes_;
    return s;
}

namespace {

// How many continuation bytes a lead byte asks for, and the bits of the character it holds. False
// for a byte that cannot start a sequence: a continuation byte on its own, C0 and C1 (which can
// only start an overlong form), and F5 and above (past U+10FFFF).
bool decode_lead(unsigned char lead, std::size_t* extra, std::uint32_t* bits) {
    if (lead >= 0xC2U && lead <= 0xDFU) {
        *extra = 1;
        *bits  = lead & 0x1FU;
        return true;
    }
    if (lead >= 0xE0U && lead <= 0xEFU) {
        *extra = 2;
        *bits  = lead & 0x0FU;
        return true;
    }
    if (lead >= 0xF0U && lead <= 0xF4U) {
        *extra = 3;
        *bits  = lead & 0x07U;
        return true;
    }
    return false;
}

// The smallest character that needs a sequence of 1 + n bytes: a smaller one in it is an overlong
// form.
constexpr std::uint32_t kSmallestWithExtra[] = {0, 0x80U, 0x800U, 0x10000U};

}  // namespace

bool is_valid_utf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto lead = static_cast<unsigned char>(text[i]);
        if (lead < 0x80U) {
            ++i;
            continue;
        }
        std::size_t extra  = 0;
        std::uint32_t code = 0;
        if (!decode_lead(lead, &extra, &code) || i + extra >= text.size()) {
            return false;  // not a lead, or the last byte of the sequence is not there
        }
        for (std::size_t k = 1; k <= extra; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0U) != 0x80U) {
                return false;
            }
            code = (code << 6U) | (next & 0x3FU);
        }
        const bool surrogate = code >= 0xD800U && code <= 0xDFFFU;
        if (code < kSmallestWithExtra[extra] || code > 0x10FFFFU || surrogate) {
            return false;
        }
        i += extra + 1;
    }
    return true;
}

WsGate::WsGate(std::uint32_t max_open) : max_open_(max_open) {}

bool WsGate::enter() {
    std::uint32_t seen = open_.load();
    for (;;) {
        if (seen >= max_open_) {
            return false;
        }
        if (open_.compare_exchange_weak(seen, seen + 1)) {
            accepted_.fetch_add(1);
            return true;
        }
    }
}

void WsGate::leave() {
    open_.fetch_sub(1);
    closed_.fetch_add(1);
}

bool WsGate::full() const {
    return open_.load() >= max_open_;
}

std::uint64_t WsGate::next_id() {
    return next_id_.fetch_add(1);
}

void WsGate::note_refused_by_cap() {
    refused_by_cap_.fetch_add(1);
}

void WsGate::note_refused_by_app() {
    refused_by_app_.fetch_add(1);
}

WsServerStats WsGate::stats() const {
    WsServerStats s;
    s.open           = open_.load();
    s.accepted       = accepted_.load();
    s.refused_by_cap = refused_by_cap_.load();
    s.refused_by_app = refused_by_app_.load();
    s.closed         = closed_.load();
    return s;
}

}  // namespace http
}  // namespace webhmi
