// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/telemetry/pump.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/telemetry/frame.h"

namespace webhmi {
namespace telemetry {

constexpr std::uint32_t kMaxRateHz = 1000;

Pump::Pump(api::IBridgeReader* reader, IFrameSink* sink, const PumpOptions& options)
    : reader_(reader), sink_(sink), options_(options), events_(options.max_events_per_tick) {}

Pump::~Pump() {
    stop();
}

bool Pump::start(std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    if (options_.rate_hz == 0 || options_.rate_hz > kMaxRateHz) {
        return fail("the telemetry rate is " + std::to_string(options_.rate_hz) +
                    " Hz: it has to be 1 to " + std::to_string(kMaxRateHz));
    }
    if (events_.empty()) {
        return fail("the pump takes no events per tick");
    }
    if (running()) {
        return fail("the pump is running already");
    }
    {
        const std::lock_guard<std::mutex> lock(wake_mutex_);
        stopping_ = false;
    }
    try {
        thread_ = std::thread([this] { run(); });
    } catch (const std::exception& e) {
        return fail(std::string("cannot create the telemetry thread: ") + e.what() +
                    " (the process may be limited in memory or in tasks)");
    }
    return true;
}

void Pump::stop() {
    {
        const std::lock_guard<std::mutex> lock(wake_mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

bool Pump::running() const {
    return thread_.joinable();
}

void Pump::run() {
    const auto period = std::chrono::nanoseconds(std::chrono::seconds(1)) / options_.rate_hz;
    auto next         = std::chrono::steady_clock::now() + period;
    std::unique_lock<std::mutex> lock(wake_mutex_);
    while (!stopping_) {
        // An absolute time, so that the period does not drift by what a tick takes.
        if (wake_.wait_until(lock, next, [this] { return stopping_; })) {
            break;
        }
        lock.unlock();
        tick();
        lock.lock();
        next += period;
        const auto now = std::chrono::steady_clock::now();
        if (next < now) {
            next = now + period;  // late by more than a period: no burst to catch up
        }
    }
}

void Pump::tick() {
    // read() is also what finds the RT side again if it restarted, so the pump keeps the reader
    // honest even when nobody asks for the status over HTTP.
    const api::BridgeSnapshot snapshot = reader_->read();
    const std::size_t taken            = reader_->drain_telemetry(events_.data(), events_.size());

    PumpCounters delta;
    delta.events = taken;
    std::string frame;
    if (taken > 0) {
        if (!sink_->has_listeners()) {
            delta.discarded = taken;
        } else {
            // The latest of each signal, in order of id.
            std::map<std::uint16_t, SignalSample> latest;
            for (std::size_t i = 0; i < taken; ++i) {
                const bridge::TelemetryEvent& e = events_[i];
                SignalSample sample;
                sample.id           = e.signal_id;
                sample.value        = e.value;
                sample.seq          = e.sequence;
                sample.ts_ns        = e.timestamp_ns;
                sample.flags        = e.flags;
                latest[e.signal_id] = sample;
            }
            std::vector<SignalSample> signals;
            signals.reserve(latest.size());
            for (const auto& entry : latest) {
                signals.push_back(entry.second);
            }
            delta.coalesced = taken - signals.size();
            frame           = build_telemetry_frame(++frame_seq_, snapshot.telemetry.dropped,
                                                    static_cast<std::uint32_t>(delta.coalesced), signals);
        }
    }
    if (!frame.empty()) {
        sink_->publish(frame);
        delta.frames = 1;
    }

    sink_->on_tick();

    const std::lock_guard<std::mutex> lock(counters_mutex_);
    ++counters_.ticks;
    counters_.frames += delta.frames;
    counters_.events += delta.events;
    counters_.coalesced += delta.coalesced;
    counters_.discarded += delta.discarded;
    counters_.rt_dropped = snapshot.telemetry.dropped;
}

PumpCounters Pump::counters() const {
    const std::lock_guard<std::mutex> lock(counters_mutex_);
    return counters_;
}

}  // namespace telemetry
}  // namespace webhmi
