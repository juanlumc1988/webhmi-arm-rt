// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// An IBridgeReader and IBridgeCommander that return whatever a test sets, so the API can be
// exercised for every state of the RT side without one.

#ifndef WEBHMI_API_FAKE_BRIDGE_H
#define WEBHMI_API_FAKE_BRIDGE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/bridge/contract.h"

namespace webhmi {
namespace api {

class FakeBridge final : public IBridgeReader, public IBridgeCommander {
public:
    BridgeSnapshot read() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++reads_;
        return snapshot_;
    }

    // What the telemetry ring would hold: queued by a test, taken by drain_telemetry().
    std::size_t drain_telemetry(bridge::TelemetryEvent* out, std::size_t max) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++drains_;
        const std::size_t n = std::min(max, events_.size());
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = events_.front();
            events_.pop_front();
        }
        return n;
    }

    void push_event(const bridge::TelemetryEvent& event) {
        const std::lock_guard<std::mutex> lock(mutex_);
        events_.push_back(event);
    }

    std::size_t queued_events() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return events_.size();
    }

    int drains() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return drains_;
    }

    void set(const BridgeSnapshot& snapshot) {
        const std::lock_guard<std::mutex> lock(mutex_);
        snapshot_ = snapshot;
    }

    // ---- IBridgeCommander: records what was asked and answers what the test says.
    struct SentCommand {
        bridge::CommandType type;
        std::int64_t argument;
        std::uint32_t id;
    };

    CommandReceipt send(bridge::CommandType type, std::int64_t argument) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        CommandReceipt receipt;
        receipt.outcome = command_outcome_;
        if (command_outcome_ == CommandOutcome::kRtUnavailable) {
            return receipt;
        }
        receipt.id = next_id_++;
        if (command_outcome_ == CommandOutcome::kQueued) {
            sent_.push_back({type, argument, receipt.id});
        }
        return receipt;
    }
    void set_command_outcome(CommandOutcome outcome) {
        const std::lock_guard<std::mutex> lock(mutex_);
        command_outcome_ = outcome;
    }
    std::vector<SentCommand> sent_commands() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return sent_;
    }

    // How many times read() has been called.
    int reads() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return reads_;
    }

private:
    mutable std::mutex mutex_;
    BridgeSnapshot snapshot_;
    std::deque<bridge::TelemetryEvent> events_;
    int reads_                      = 0;
    int drains_                     = 0;
    CommandOutcome command_outcome_ = CommandOutcome::kQueued;
    std::uint32_t next_id_          = 1;
    std::vector<SentCommand> sent_;
};

}  // namespace api
}  // namespace webhmi

#endif  // WEBHMI_API_FAKE_BRIDGE_H
