// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// E4.2: the telemetry pump and the message it builds. The pump's work of one tick is done on the
// test's thread against a fake bridge and a sink that keeps what it is given, so that every case is
// exact; the thread and its timer are tested for what they promise (a rate that is not exceeded, a
// stop that is prompt), with bounds that a loaded machine does not break.

#include "webhmi/telemetry/pump.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <gtest/gtest.h>

#include "webhmi/api/bridge_reader.h"
#include "webhmi/api/fake_bridge.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/telemetry/frame.h"

namespace {

using namespace std::chrono_literals;

using Json = nlohmann::json;
using webhmi::api::FakeBridge;
using webhmi::bridge::TelemetryEvent;
using webhmi::telemetry::build_telemetry_frame;
using webhmi::telemetry::IFrameSink;
using webhmi::telemetry::Pump;
using webhmi::telemetry::PumpOptions;
using webhmi::telemetry::SignalSample;

TelemetryEvent event(std::uint16_t signal, std::int64_t value, std::uint32_t sequence,
                     std::uint64_t ts_ns = 1000) {
    TelemetryEvent e{};
    e.signal_id    = signal;
    e.value        = value;
    e.sequence     = sequence;
    e.timestamp_ns = ts_ns;
    return e;
}

class CapturingSink final : public IFrameSink {
public:
    bool listeners = true;

    bool has_listeners() const override { return listeners; }
    void publish(const std::string& frame) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        frames_.push_back(frame);
    }
    std::vector<std::string> frames() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return frames_;
    }
    std::size_t count() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return frames_.size();
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::string> frames_;
};

}  // namespace

// ---- the message ------------------------------------------------------------------------

TEST(TelemetryFrame, IsTheDocumentedShapeWithTheKeysInAFixedOrder) {
    const std::string frame =
        build_telemetry_frame(12, 3, 5, {SignalSample{1, -5, 40, 98700, 0}, {2, 7, 41, 98750, 4}});
    EXPECT_EQ(frame,
              "{\"v\":1,\"type\":\"telemetry\",\"seq\":12,\"ts_ns\":98750,\"rt_dropped\":3,"
              "\"coalesced\":5,\"signals\":[{\"id\":1,\"value\":-5,\"seq\":40,\"ts_ns\":98700,"
              "\"flags\":0},{\"id\":2,\"value\":7,\"seq\":41,\"ts_ns\":98750,\"flags\":4}]}");
    // And it is JSON.
    const Json parsed = Json::parse(frame);
    EXPECT_EQ(parsed.at("v"), 1);
    EXPECT_EQ(parsed.at("signals").size(), 2U);
}

TEST(TelemetryFrame, CarriesTheExtremesOfEveryFieldWithoutLosingABit) {
    const std::string frame = build_telemetry_frame(
        std::numeric_limits<std::uint64_t>::max(), std::numeric_limits<std::uint32_t>::max(),
        std::numeric_limits<std::uint32_t>::max(),
        {SignalSample{65535, std::numeric_limits<std::int64_t>::min(),
                      std::numeric_limits<std::uint32_t>::max(),
                      std::numeric_limits<std::uint64_t>::max(), 65535}});
    EXPECT_NE(frame.find("\"value\":-9223372036854775808"), std::string::npos) << frame;
    EXPECT_NE(frame.find("\"ts_ns\":18446744073709551615"), std::string::npos) << frame;
    EXPECT_NE(frame.find("\"seq\":18446744073709551615"), std::string::npos) << frame;
    EXPECT_NE(frame.find("\"id\":65535"), std::string::npos) << frame;
    Json parsed;
    EXPECT_NO_THROW(parsed = Json::parse(frame));
}

TEST(TelemetryFrame, NoSignalsIsAnEmptyListAndNotAMissingKey) {
    const std::string frame = build_telemetry_frame(1, 0, 0, {});
    EXPECT_NE(frame.find("\"signals\":[]"), std::string::npos) << frame;
    EXPECT_EQ(Json::parse(frame).at("ts_ns"), 0);
}

// ---- one tick ---------------------------------------------------------------------------

TEST(TelemetryPump, ATickWithNothingQueuedSendsNothing) {
    FakeBridge bridge;
    CapturingSink sink;
    Pump pump(&bridge, &sink, PumpOptions());
    pump.tick();
    pump.tick();
    EXPECT_EQ(sink.count(), 0U) << "a quiet system costs no frames";
    EXPECT_EQ(pump.counters().ticks, 2U);
    EXPECT_EQ(pump.counters().frames, 0U);
    EXPECT_EQ(bridge.drains(), 2) << "the ring was looked at each time";
}

TEST(TelemetryPump, KeepsTheLatestOfEachSignalAndSendsOneFrameInOrderOfId) {
    FakeBridge bridge;
    CapturingSink sink;
    Pump pump(&bridge, &sink, PumpOptions());
    bridge.push_event(event(3, 30, 1, 100));
    bridge.push_event(event(1, 10, 2, 110));
    bridge.push_event(event(3, 31, 3, 120));
    bridge.push_event(event(2, 20, 4, 130));
    bridge.push_event(event(1, 11, 5, 140));
    bridge.push_event(event(3, 32, 6, 150));
    pump.tick();

    ASSERT_EQ(sink.count(), 1U) << "one frame for the tick";
    const Json frame = Json::parse(sink.frames()[0]);
    ASSERT_EQ(frame.at("signals").size(), 3U);
    EXPECT_EQ(frame.at("signals")[0].at("id"), 1);
    EXPECT_EQ(frame.at("signals")[0].at("value"), 11) << "the later of the two of signal 1";
    EXPECT_EQ(frame.at("signals")[1].at("id"), 2);
    EXPECT_EQ(frame.at("signals")[1].at("value"), 20);
    EXPECT_EQ(frame.at("signals")[2].at("id"), 3);
    EXPECT_EQ(frame.at("signals")[2].at("value"), 32);
    EXPECT_EQ(frame.at("signals")[2].at("seq"), 6) << "with the sequence of that very event";
    EXPECT_EQ(frame.at("coalesced"), 3) << "six events, three signals";
    EXPECT_EQ(frame.at("ts_ns"), 150) << "the latest of the signals";
    EXPECT_EQ(bridge.queued_events(), 0U);
}

TEST(TelemetryPump, FramesAreNumberedFromOneAndTheCountersCountWhatHappened) {
    FakeBridge bridge;
    CapturingSink sink;
    Pump pump(&bridge, &sink, PumpOptions());
    for (int tick = 0; tick < 3; ++tick) {
        bridge.push_event(event(1, tick, static_cast<std::uint32_t>(2 * tick)));
        bridge.push_event(event(1, tick + 100, static_cast<std::uint32_t>(2 * tick + 1)));
        pump.tick();
    }
    pump.tick();  // nothing this time
    const std::vector<std::string> frames = sink.frames();
    ASSERT_EQ(frames.size(), 3U);
    EXPECT_EQ(Json::parse(frames[0]).at("seq"), 1);
    EXPECT_EQ(Json::parse(frames[1]).at("seq"), 2);
    EXPECT_EQ(Json::parse(frames[2]).at("seq"), 3);
    const webhmi::telemetry::PumpCounters c = pump.counters();
    EXPECT_EQ(c.ticks, 4U);
    EXPECT_EQ(c.frames, 3U);
    EXPECT_EQ(c.events, 6U);
    EXPECT_EQ(c.coalesced, 3U);
    EXPECT_EQ(c.discarded, 0U);
}

TEST(TelemetryPump, WithNobodyListeningTheEventsAreTakenOffAndNoFrameIsBuilt) {
    FakeBridge bridge;
    CapturingSink sink;
    sink.listeners = false;
    Pump pump(&bridge, &sink, PumpOptions());
    for (int i = 0; i < 5; ++i) {
        bridge.push_event(event(1, i, static_cast<std::uint32_t>(i)));
    }
    pump.tick();
    EXPECT_EQ(bridge.queued_events(), 0U) << "the ring is kept from filling for want of a reader";
    EXPECT_EQ(sink.count(), 0U);
    EXPECT_EQ(pump.counters().discarded, 5U);
    EXPECT_EQ(pump.counters().frames, 0U);

    // And the first frame to somebody who connects is number 1: nothing was built meanwhile.
    sink.listeners = true;
    bridge.push_event(event(1, 9, 9));
    pump.tick();
    ASSERT_EQ(sink.count(), 1U);
    EXPECT_EQ(Json::parse(sink.frames()[0]).at("seq"), 1);
}

TEST(TelemetryPump, ATickTakesAtMostWhatItIsAllowedAndTheRestWaitsForTheNext) {
    FakeBridge bridge;
    CapturingSink sink;
    PumpOptions options;
    options.max_events_per_tick = 10;
    Pump pump(&bridge, &sink, options);
    for (int i = 0; i < 25; ++i) {
        bridge.push_event(event(static_cast<std::uint16_t>(i), i, static_cast<std::uint32_t>(i)));
    }
    pump.tick();
    EXPECT_EQ(bridge.queued_events(), 15U) << "the work of a tick is bounded";
    pump.tick();
    pump.tick();
    EXPECT_EQ(bridge.queued_events(), 0U);
    EXPECT_EQ(pump.counters().events, 25U);
    ASSERT_EQ(sink.count(), 3U);
    // Oldest first: the first frame has signals 0 to 9, the last 20 to 24.
    EXPECT_EQ(Json::parse(sink.frames()[0]).at("signals")[0].at("id"), 0);
    EXPECT_EQ(Json::parse(sink.frames()[2]).at("signals")[0].at("id"), 20);
}

TEST(TelemetryPump, TheCounterOfEventsTheRingDroppedIsReportedAsItIs) {
    FakeBridge bridge;
    webhmi::api::BridgeSnapshot snapshot;
    snapshot.connected         = true;
    snapshot.telemetry.dropped = 4000000000U;  // near the wrap of 2^32
    bridge.set(snapshot);
    CapturingSink sink;
    Pump pump(&bridge, &sink, PumpOptions());
    bridge.push_event(event(1, 1, 1));
    pump.tick();
    ASSERT_EQ(sink.count(), 1U);
    EXPECT_EQ(Json::parse(sink.frames()[0]).at("rt_dropped"), 4000000000U);
    EXPECT_EQ(pump.counters().rt_dropped, 4000000000U);
}

TEST(TelemetryPump, EachTickAsksTheReaderForTheStatusSoThatItFindsTheRtSideAgain) {
    FakeBridge bridge;
    CapturingSink sink;
    Pump pump(&bridge, &sink, PumpOptions());
    pump.tick();
    pump.tick();
    pump.tick();
    EXPECT_EQ(bridge.reads(), 3);
}

// ---- the thread -------------------------------------------------------------------------

TEST(TelemetryPumpThread, DoesNotExceedItsRateWhateverTheRtSideProduces) {
    FakeBridge bridge;
    CapturingSink sink;
    PumpOptions options;
    options.rate_hz = 20;
    Pump pump(&bridge, &sink, options);
    std::string error;
    ASSERT_TRUE(pump.start(&error)) << error;

    // The RT side produces far faster than the rate, for one second.
    std::atomic<bool> stop{false};
    std::thread producer([&] {
        std::uint32_t n = 0;
        while (!stop.load()) {
            bridge.push_event(event(1, n, n));
            ++n;
            std::this_thread::sleep_for(200us);
        }
    });
    std::this_thread::sleep_for(1s);
    stop = true;
    producer.join();
    pump.stop();

    const std::size_t frames = sink.count();
    EXPECT_LE(frames, 22U) << "20 Hz for one second, and not a frame more than a tick or two over";
    EXPECT_GE(frames, 8U) << "and it did run";
    EXPECT_GT(pump.counters().coalesced, 100U) << "the events in between were coalesced";
}

namespace {

// A sink that is slow once, as a machine can be (a stop of the process, a swap, a busy CPU), and
// notes when each frame came and when the stall ended.
class StallingSink final : public IFrameSink {
public:
    bool has_listeners() const override { return true; }
    void publish(const std::string& /*frame*/) override {
        std::size_t index = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            times_.push_back(std::chrono::steady_clock::now());
            index = times_.size();
        }
        if (index == 1) {
            std::this_thread::sleep_for(300ms);
            const std::lock_guard<std::mutex> lock(mutex_);
            stall_end_ = std::chrono::steady_clock::now();
        }
    }
    std::vector<std::chrono::steady_clock::time_point> times() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return times_;
    }
    std::chrono::steady_clock::time_point stall_end() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return stall_end_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::chrono::steady_clock::time_point> times_;
    std::chrono::steady_clock::time_point stall_end_;
};

}  // namespace

TEST(TelemetryPumpThread, AfterAStallItGoesBackToItsRateAndDoesNotCatchUpWithABurst) {
    constexpr std::size_t kFramesAfter = 8;
    constexpr auto kPeriod             = 20ms;  // 50 Hz
    FakeBridge bridge;
    StallingSink sink;
    PumpOptions options;
    options.rate_hz = 50;
    Pump pump(&bridge, &sink, options);
    std::atomic<bool> stop{false};
    std::thread producer([&] {
        std::uint32_t n = 0;
        while (!stop.load()) {
            bridge.push_event(event(1, n, n));
            ++n;
            std::this_thread::sleep_for(1ms);
        }
    });
    ASSERT_TRUE(pump.start(nullptr));
    // Until it has sent a few frames after the stall, however long a busy machine takes (a fixed
    // time of the test is what a slow runner would end before).
    const auto limit = std::chrono::steady_clock::now() + 20s;
    while (sink.times().size() < kFramesAfter + 1 && std::chrono::steady_clock::now() < limit) {
        std::this_thread::sleep_for(10ms);
    }
    stop = true;
    producer.join();
    pump.stop();

    const auto times = sink.times();
    ASSERT_GE(times.size(), kFramesAfter + 1) << "it went on after the stall";
    // The first frame stalled for 300 ms, which is 15 periods. Catching up would be 15 frames one
    // after another, right after the stall. The timer is an absolute time that is moved forward
    // from the end of the stall, so the n-th frame after it cannot come before n periods have gone
    // by, however late the scheduler runs the ones before (a late frame is followed by one that is
    // not late, which is a short gap and is no burst). A little is allowed for the clock.
    const auto stall_end = sink.stall_end();
    for (std::size_t n = 1; n < times.size(); ++n) {
        const auto since =
            std::chrono::duration_cast<std::chrono::milliseconds>(times[n] - stall_end);
        const auto due = std::chrono::duration_cast<std::chrono::milliseconds>(kPeriod) *
                         static_cast<long long>(n);
        EXPECT_GE(since.count() + 3, due.count())
            << "frame " << n << " after the stall came " << since.count()
            << " ms after it, before its " << due.count()
            << " ms: the ones missed were made up for";
    }
}

TEST(TelemetryPumpThread, StopsAtOnceEvenWhenTheNextTickIsAFullPeriodAway) {
    FakeBridge bridge;
    CapturingSink sink;
    PumpOptions options;
    options.rate_hz = 1;
    Pump pump(&bridge, &sink, options);
    ASSERT_TRUE(pump.start(nullptr));
    EXPECT_TRUE(pump.running());
    const auto before = std::chrono::steady_clock::now();
    pump.stop();
    const auto took = std::chrono::steady_clock::now() - before;
    EXPECT_LT(took, 500ms) << "it does not wait for the timer";
    EXPECT_FALSE(pump.running());
    pump.stop();  // twice is fine
}

TEST(TelemetryPumpThread, CanBeStartedAgainAfterItStopped) {
    FakeBridge bridge;
    CapturingSink sink;
    PumpOptions options;
    options.rate_hz = 200;
    Pump pump(&bridge, &sink, options);
    for (int round = 0; round < 2; ++round) {
        ASSERT_TRUE(pump.start(nullptr)) << round;
        bridge.push_event(event(1, round, static_cast<std::uint32_t>(round)));
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (sink.count() <= static_cast<std::size_t>(round) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        pump.stop();
        EXPECT_EQ(sink.count(), static_cast<std::size_t>(round) + 1) << round;
    }
}

TEST(TelemetryPumpThread, RefusesARateOutsideOneToAThousandAndASecondStart) {
    FakeBridge bridge;
    CapturingSink sink;
    for (const std::uint32_t rate : {0U, 1001U}) {
        PumpOptions options;
        options.rate_hz = rate;
        Pump pump(&bridge, &sink, options);
        std::string error;
        EXPECT_FALSE(pump.start(&error)) << rate;
        EXPECT_NE(error.find("1 to 1000"), std::string::npos) << error;
        EXPECT_FALSE(pump.running());
    }
    Pump pump(&bridge, &sink, PumpOptions());
    ASSERT_TRUE(pump.start(nullptr));
    std::string error;
    EXPECT_FALSE(pump.start(&error));
    EXPECT_NE(error.find("running already"), std::string::npos) << error;
}

TEST(TelemetryPumpThread, TheDestructorStopsTheThread) {
    FakeBridge bridge;
    CapturingSink sink;
    {
        PumpOptions options;
        options.rate_hz = 100;
        Pump pump(&bridge, &sink, options);
        ASSERT_TRUE(pump.start(nullptr));
        std::this_thread::sleep_for(30ms);
    }  // would end the process if the thread were still joinable
    SUCCEED();
}
