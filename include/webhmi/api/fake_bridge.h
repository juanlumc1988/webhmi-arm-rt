// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// An IBridgeReader that returns whatever a test sets, so the API can be
// exercised for every state of the RT side without one.

#ifndef WEBHMI_API_FAKE_BRIDGE_H
#define WEBHMI_API_FAKE_BRIDGE_H

#include <mutex>

#include "webhmi/api/bridge_reader.h"

namespace webhmi {
namespace api {

class FakeBridge final : public IBridgeReader {
public:
    BridgeSnapshot read() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++reads_;
        return snapshot_;
    }

    void set(const BridgeSnapshot& snapshot) {
        const std::lock_guard<std::mutex> lock(mutex_);
        snapshot_ = snapshot;
    }

    // How many times read() has been called.
    int reads() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return reads_;
    }

private:
    mutable std::mutex mutex_;
    BridgeSnapshot snapshot_;
    int reads_ = 0;
};

}  // namespace api
}  // namespace webhmi

#endif  // WEBHMI_API_FAKE_BRIDGE_H
