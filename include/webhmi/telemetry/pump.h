// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The telemetry pump (E4.2, docs/adr/0007): the one consumer of the telemetry ring on the web side.
// A thread of its own, on a timer at the rate of `telemetry.rate_hz`, that each tick
//
//   1. takes what the RT side queued off the ring (at most max_events_per_tick),
//   2. keeps, for each signal, the latest of its events (what a client wants after a pause is the
//      present, not the history) and counts the rest as coalesced,
//   3. builds one message and hands it to the sink, which delivers it to the clients.
//
// A tick with nothing queued sends nothing: a quiet system costs no frames, and a client that sees
// none knows the stream is paused. With nobody to send to, the events are still taken off the ring,
// so that it does not fill for want of a reader (which would make the RT side's drop counter say
// "nobody was listening" and not "the ring is too small"), and no message is built.
//
// What it costs the RT side is what the ring already costs it: nothing. The pump only reads the
// consumer's index and writes it back, on a line of its own, and waits for nothing the RT side
// holds.
//
// The thread is created by start(), after the resources of the process are applied, so that it runs
// under them (niceness, CPUs, policy, stack size).

#ifndef WEBHMI_TELEMETRY_PUMP_H
#define WEBHMI_TELEMETRY_PUMP_H

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/bridge/contract.h"

namespace webhmi {
namespace telemetry {

// Where the frames go.
class IFrameSink {
public:
    IFrameSink()                             = default;
    IFrameSink(const IFrameSink&)            = delete;
    IFrameSink& operator=(const IFrameSink&) = delete;
    virtual ~IFrameSink()                    = default;

    // Whether anyone would receive a frame now. Advice: it may change the next instant.
    virtual bool has_listeners() const = 0;

    // Hands over one frame, a complete message. Never blocks, and may be called from the pump's
    // thread only.
    virtual void publish(const std::string& frame) = 0;

    // Called by the pump at the end of every tick, whether there was a frame or not: the thread
    // that a sink with something to do from time to time (looking at its sessions) has no other
    // way to get. Never blocks for long; the default does nothing.
    virtual void on_tick() {}
};

struct PumpOptions {
    // Frames a second, at most: the period is its inverse. 1 to 1000.
    std::uint32_t rate_hz = 10;

    // The most events taken off the ring in one tick, so that the work of a tick is bounded
    // whatever the RT side produces; what is left is taken in the next.
    std::size_t max_events_per_tick = 4096;
};

struct PumpCounters {
    std::uint64_t ticks      = 0;
    std::uint64_t frames     = 0;  // handed to the sink
    std::uint64_t events     = 0;  // taken off the ring
    std::uint64_t coalesced  = 0;  // taken off and replaced by a newer event of the same signal
    std::uint64_t discarded  = 0;  // taken off with nobody to send them to
    std::uint32_t rt_dropped = 0;  // the ring's counter of events the RT side could not queue
};

class Pump {
public:
    // `reader` and `sink` outlive the pump.
    Pump(api::IBridgeReader* reader, IFrameSink* sink, const PumpOptions& options);
    ~Pump();  // stops
    Pump(const Pump&)            = delete;
    Pump& operator=(const Pump&) = delete;

    // Makes the thread. False, with the reason in `*error` if given, if the rate is not 1 to 1000,
    // it is running already, or the system will not give a thread (a limit on the memory or the
    // tasks of the process, which a configuration can set).
    bool start(std::string* error);

    // Ends the thread, which finishes the tick it is in. Safe to call when not running, and more
    // than once.
    void stop();

    bool running() const;

    // One tick, on the calling thread: what the thread does at each period. For tests, and not to
    // be called while the thread runs.
    void tick();

    PumpCounters counters() const;

private:
    void run();

    api::IBridgeReader* const reader_;
    IFrameSink* const sink_;
    const PumpOptions options_;

    std::vector<bridge::TelemetryEvent> events_;  // scratch of tick()
    std::uint64_t frame_seq_ = 0;                 // tick() only

    mutable std::mutex counters_mutex_;
    PumpCounters counters_;

    mutable std::mutex wake_mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;  // under wake_mutex_
    std::thread thread_;
};

}  // namespace telemetry
}  // namespace webhmi

#endif  // WEBHMI_TELEMETRY_PUMP_H
