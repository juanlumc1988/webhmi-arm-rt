// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/bridge/shm_region.h"

#include <fcntl.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include "webhmi/bridge/contract.h"

using namespace webhmi::bridge;  // NOLINT(google-build-using-namespace)

namespace {

// A name no other test, run or process uses, so that a leftover from a crashed
// run cannot make a test fail for the wrong reason.
std::string unique_name() {
    static std::atomic<int> counter{0};
    return "/webhmi-test-" + std::to_string(::getpid()) + "-" + std::to_string(counter++);
}

CreateOptions defaults() {
    return {};
}

TelemetryEvent event(std::uint32_t sequence) {
    TelemetryEvent e{};
    e.sequence     = sequence;
    e.timestamp_ns = static_cast<std::uint64_t>(sequence) * 10U;
    e.value        = static_cast<std::int64_t>(sequence);
    return e;
}

// Maps a region's file directly, to damage its header the way a stray write
// would and see what attach() makes of it.
class RawMapping {
public:
    explicit RawMapping(const std::string& name) {
        const int fd = ::shm_open(name.c_str(), O_RDWR, 0);
        EXPECT_GE(fd, 0);
        struct stat st;
        EXPECT_EQ(::fstat(fd, &st), 0);
        bytes_ = static_cast<std::size_t>(st.st_size);
        base_  = ::mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close(fd);
        EXPECT_NE(base_, MAP_FAILED);
    }
    ~RawMapping() { ::munmap(base_, bytes_); }
    RawMapping(const RawMapping&)            = delete;
    RawMapping& operator=(const RawMapping&) = delete;

    RegionHeader* header() { return static_cast<RegionHeader*>(base_); }

private:
    void* base_        = nullptr;
    std::size_t bytes_ = 0;
};

}  // namespace

TEST(ShmRegionNames, BadNamesAreRefusedEverywhere) {
    const std::string too_long = "/" + std::string(49, 'a');
    const char* const bad[]    = {"",   "x",    "/",    "//", "/a/b", "/..",
                                  "/.", "/a b", "/a\n", "/é", "/a*",  too_long.c_str()};
    for (const char* name : bad) {
        SharedRegion region;
        EXPECT_EQ(SharedRegion::create(name, defaults(), &region).status, OpenStatus::kBadName)
            << "create '" << name << "'";
        EXPECT_EQ(SharedRegion::attach(name, &region).status, OpenStatus::kBadName)
            << "attach '" << name << "'";
        EXPECT_FALSE(SharedRegion::unlink(name)) << "unlink '" << name << "'";
        EXPECT_FALSE(region.valid());
    }
    EXPECT_FALSE(SharedRegion::unlink(nullptr));

    // The limit is exact: 48 characters after the slash are fine.
    const std::string longest = "/" + std::string(40, 'a') + std::to_string(::getpid() % 100000);
    SharedRegion region;
    EXPECT_TRUE(SharedRegion::create(longest.substr(0, 49).c_str(), defaults(), &region).ok());
}

TEST(ShmRegionNames, ValidNameSaysWhatCreateAndAttachWouldTake) {
    const std::string longest  = "/" + std::string(48, 'a');
    const std::string too_long = "/" + std::string(49, 'a');
    for (const char* name : {"/webhmi", "/a", "/A-b_c.d", "/0", longest.c_str()}) {
        EXPECT_TRUE(SharedRegion::valid_name(name)) << name;
    }
    for (const char* name : {"", "x", "/", "//", "/a/b", "/..", "/.", "/a b", "/a\n", "/a*",
                             "webhmi", too_long.c_str()}) {
        EXPECT_FALSE(SharedRegion::valid_name(name)) << name;
    }
    EXPECT_FALSE(SharedRegion::valid_name(nullptr));
}

TEST(ShmRegionNames, NullArgumentsAreRefused) {
    const std::string name = unique_name();
    SharedRegion region;
    EXPECT_EQ(SharedRegion::create(name.c_str(), defaults(), nullptr).status,
              OpenStatus::kBadParams);
    EXPECT_EQ(SharedRegion::attach(name.c_str(), nullptr).status, OpenStatus::kBadParams);
    EXPECT_EQ(SharedRegion::create(nullptr, defaults(), &region).status, OpenStatus::kBadName);
    EXPECT_EQ(SharedRegion::attach(nullptr, &region).status, OpenStatus::kBadName);
}

TEST(ShmRegion, ChannelsWorkBetweenTwoMappingsOfOneRegion) {
    const std::string name = unique_name();
    SharedRegion creator;
    SharedRegion other;
    ASSERT_TRUE(SharedRegion::create(name.c_str(), defaults(), &creator).ok());
    ASSERT_TRUE(SharedRegion::attach(name.c_str(), &other).ok());

    EXPECT_EQ(creator.bytes(), other.bytes());
    EXPECT_EQ(other.header().magic.load(), kMagic);
    EXPECT_EQ(other.header().region_bytes, creator.bytes());

    // RT -> web: telemetry ring and status snapshot.
    ASSERT_TRUE(creator.telemetry().try_push(event(5)));
    TelemetryEvent got{};
    ASSERT_TRUE(other.telemetry().try_pop(&got));
    EXPECT_EQ(got.sequence, 5U);

    Status status{};
    status.cycle_count = 42;
    creator.status().publish(status);
    Status seen{};
    ASSERT_TRUE(other.status().try_read(&seen));
    EXPECT_EQ(seen.cycle_count, 42U);

    // web -> RT: command ring and setpoint mailbox.
    Command command{};
    command.id = 9;
    ASSERT_TRUE(other.commands().try_push(command));
    Command received{};
    ASSERT_TRUE(creator.commands().try_pop(&received));
    EXPECT_EQ(received.id, 9U);

    Setpoints sp{};
    sp.values[1] = -3;
    other.setpoints().publish(sp);
    ASSERT_TRUE(creator.setpoints().update());
    EXPECT_EQ(creator.setpoints().latest().values[1], -3);
}

TEST(ShmRegion, CreatingAnExistingNameFailsAndLeavesTheOutputAlone) {
    const std::string name = unique_name();
    SharedRegion first;
    ASSERT_TRUE(SharedRegion::create(name.c_str(), defaults(), &first).ok());

    SharedRegion second;
    EXPECT_EQ(SharedRegion::create(name.c_str(), defaults(), &second).status,
              OpenStatus::kAlreadyExists);
    EXPECT_FALSE(second.valid());
    EXPECT_TRUE(first.valid()) << "the existing region is not disturbed";
}

TEST(ShmRegion, BadRingSizesAreRefusedAndLeaveNothingBehind) {
    const std::string name = unique_name();
    CreateOptions options;
    options.layout.telemetry_slots = 3;

    SharedRegion region;
    EXPECT_EQ(SharedRegion::create(name.c_str(), options, &region).status, OpenStatus::kBadParams);
    EXPECT_EQ(SharedRegion::attach(name.c_str(), &region).status, OpenStatus::kNotFound);
}

TEST(ShmRegion, AttachingAMissingRegionReportsItAfterTheWait) {
    const std::string name = unique_name();
    SharedRegion region;
    EXPECT_EQ(SharedRegion::attach(name.c_str(), &region).status, OpenStatus::kNotFound);

    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(SharedRegion::attach(name.c_str(), &region, 60).status, OpenStatus::kNotFound);
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count();
    EXPECT_GE(waited, 55) << "it must wait the time it was given";
    EXPECT_LT(waited, 2000) << "and not much longer";
}

TEST(ShmRegion, AttachWaitsForACreatorThatStartsLater) {
    const std::string name = unique_name();
    std::atomic<bool> release{false};
    OpenResult creation;

    std::thread creator([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        SharedRegion region;
        creation = SharedRegion::create(name.c_str(), defaults(), &region);
        while (!release.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    SharedRegion attached;
    const OpenResult result = SharedRegion::attach(name.c_str(), &attached, 5000);
    release.store(true, std::memory_order_release);
    creator.join();

    EXPECT_TRUE(creation.ok());
    EXPECT_TRUE(result.ok()) << to_string(result.status);
}

TEST(ShmRegion, ARegionWhoseCreatorHasNotFinishedIsNotReadyAndNeverRead) {
    const std::string name = unique_name();
    RegionHeader scratch;
    std::size_t total = 0;
    ASSERT_EQ(compute_layout(LayoutParams(), &scratch, &total), LayoutStatus::kOk);

    // What a creator leaves for a moment: an object of the right size, all zeros.
    const int fd = ::shm_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
    ASSERT_GE(fd, 0);
    ASSERT_EQ(::ftruncate(fd, static_cast<off_t>(total)), 0);

    SharedRegion region;
    EXPECT_EQ(SharedRegion::attach(name.c_str(), &region).status, OpenStatus::kNotReady);
    EXPECT_EQ(SharedRegion::attach(name.c_str(), &region, 20).status, OpenStatus::kNotReady);

    // And a creator that has not even sized it yet.
    ASSERT_EQ(::ftruncate(fd, 10), 0);
    EXPECT_EQ(SharedRegion::attach(name.c_str(), &region).status, OpenStatus::kNotReady);
    EXPECT_FALSE(region.valid());

    ::close(fd);
    EXPECT_TRUE(SharedRegion::unlink(name.c_str()));
}

TEST(ShmRegion, AttachRejectsAnObjectThatDoesNotMatchTheContract) {
    const std::string name = unique_name();
    SharedRegion creator;
    ASSERT_TRUE(SharedRegion::create(name.c_str(), defaults(), &creator).ok());
    RawMapping raw(name);
    RegionHeader* h = raw.header();
    SharedRegion region;

    h->version_major = static_cast<std::uint16_t>(kVersionMajor + 1);
    OpenResult r     = SharedRegion::attach(name.c_str(), &region);
    EXPECT_EQ(r.status, OpenStatus::kInvalidRegion);
    EXPECT_EQ(r.header_status, HeaderStatus::kIncompatibleVersion);
    h->version_major = kVersionMajor;

    h->magic.store(0x12345678U);
    r = SharedRegion::attach(name.c_str(), &region);
    EXPECT_EQ(r.status, OpenStatus::kInvalidRegion) << "a non-zero wrong magic is not 'not ready'";
    EXPECT_EQ(r.header_status, HeaderStatus::kBadMagic);
    h->magic.store(kMagic);

    h->channels[0].slot_size += 8;
    r = SharedRegion::attach(name.c_str(), &region);
    EXPECT_EQ(r.status, OpenStatus::kInvalidRegion);
    EXPECT_EQ(r.header_status, HeaderStatus::kBadChannel);
    h->channels[0].slot_size -= 8;

    EXPECT_TRUE(SharedRegion::attach(name.c_str(), &region).ok()) << "and once repaired, it works";
}

TEST(ShmRegion, PermissionsAreTheRequestedOnesWhateverTheUmask) {
    const mode_t old_umask = ::umask(0077);
    const std::string name = unique_name();
    CreateOptions options;
    options.mode = 0640;

    SharedRegion region;
    ASSERT_TRUE(SharedRegion::create(name.c_str(), options, &region).ok());
    ::umask(old_umask);

    const int fd = ::shm_open(name.c_str(), O_RDONLY, 0);
    ASSERT_GE(fd, 0);
    struct stat st;
    ASSERT_EQ(::fstat(fd, &st), 0);
    ::close(fd);
    EXPECT_EQ(st.st_mode & 0777U, 0640U) << "fchmod must win over the umask";
}

TEST(ShmRegion, AnotherGroupCanBeGivenAccess) {
    const std::string name = unique_name();
    CreateOptions options;
    options.group_id = static_cast<int>(::getegid());  // a group this process belongs to

    SharedRegion region;
    ASSERT_TRUE(SharedRegion::create(name.c_str(), options, &region).ok());
    const int fd = ::shm_open(name.c_str(), O_RDONLY, 0);
    ASSERT_GE(fd, 0);
    struct stat st;
    ASSERT_EQ(::fstat(fd, &st), 0);
    ::close(fd);
    EXPECT_EQ(st.st_gid, ::getegid());
}

TEST(ShmRegion, TheNameIsRemovedOnCloseUnlessAskedOtherwise) {
    const std::string kept    = unique_name();
    const std::string removed = unique_name();
    {
        CreateOptions keep;
        keep.unlink_on_close = false;
        SharedRegion a;
        SharedRegion b;
        ASSERT_TRUE(SharedRegion::create(kept.c_str(), keep, &a).ok());
        ASSERT_TRUE(SharedRegion::create(removed.c_str(), defaults(), &b).ok());
    }
    SharedRegion probe;
    EXPECT_TRUE(SharedRegion::attach(kept.c_str(), &probe).ok());
    EXPECT_EQ(SharedRegion::attach(removed.c_str(), &probe).status, OpenStatus::kNotFound);
    probe = SharedRegion();
    EXPECT_TRUE(SharedRegion::unlink(kept.c_str()));
    EXPECT_FALSE(SharedRegion::unlink(kept.c_str())) << "already gone";
}

TEST(ShmRegion, AttachedProcessKeepsWorkingAfterTheNameIsRemoved) {
    const std::string name = unique_name();
    SharedRegion creator;
    SharedRegion other;
    ASSERT_TRUE(SharedRegion::create(name.c_str(), defaults(), &creator).ok());
    ASSERT_TRUE(SharedRegion::attach(name.c_str(), &other).ok());

    ASSERT_TRUE(SharedRegion::unlink(name.c_str()));
    ASSERT_TRUE(creator.telemetry().try_push(event(1)));
    TelemetryEvent got{};
    ASSERT_TRUE(other.telemetry().try_pop(&got));
    EXPECT_EQ(got.sequence, 1U);
}

TEST(ShmRegion, AdoptingResumesAnExistingRegionWithItsData) {
    const std::string name = unique_name();
    {
        CreateOptions keep;
        keep.unlink_on_close = false;
        SharedRegion first;
        ASSERT_TRUE(SharedRegion::create(name.c_str(), keep, &first).ok());
        for (std::uint32_t i = 0; i < 3; ++i) {
            ASSERT_TRUE(first.telemetry().try_push(event(i)));
        }
        Status s{};
        s.cycle_count = 77;
        first.status().publish(s);
    }  // the producer "dies"; the region stays

    CreateOptions adopt;
    adopt.on_existing = ExistingPolicy::kAdopt;
    SharedRegion second;
    const OpenResult r = SharedRegion::create(name.c_str(), adopt, &second);
    ASSERT_TRUE(r.ok()) << to_string(r.status);

    for (std::uint32_t i = 0; i < 3; ++i) {
        TelemetryEvent got{};
        ASSERT_TRUE(second.telemetry().try_pop(&got));
        EXPECT_EQ(got.sequence, i);
    }
    Status seen{};
    ASSERT_TRUE(second.status().try_read(&seen));
    EXPECT_EQ(seen.cycle_count, 77U);

    SharedRegion third;
    EXPECT_EQ(SharedRegion::create(name.c_str(), defaults(), &third).status,
              OpenStatus::kAlreadyExists)
        << "without the adopt policy an existing name is still an error";
}

TEST(ShmRegion, AdoptingRefusesALayoutOrAnObjectItDoesNotMatch) {
    const std::string name = unique_name();
    SharedRegion original;
    ASSERT_TRUE(SharedRegion::create(name.c_str(), defaults(), &original).ok());

    CreateOptions bigger;
    bigger.on_existing            = ExistingPolicy::kAdopt;
    bigger.layout.telemetry_slots = 2048;
    SharedRegion region;
    EXPECT_EQ(SharedRegion::create(name.c_str(), bigger, &region).status,
              OpenStatus::kLayoutMismatch);

    RawMapping raw(name);
    raw.header()->version_major = static_cast<std::uint16_t>(kVersionMajor + 1);
    CreateOptions same;
    same.on_existing = ExistingPolicy::kAdopt;
    EXPECT_EQ(SharedRegion::create(name.c_str(), same, &region).status, OpenStatus::kInvalidRegion);
    EXPECT_FALSE(region.valid());
    raw.header()->version_major = kVersionMajor;
}

TEST(ShmRegion, MovingTransfersOwnershipExactlyOnce) {
    const std::string name = unique_name();
    {
        SharedRegion a;
        ASSERT_TRUE(SharedRegion::create(name.c_str(), defaults(), &a).ok());
        SharedRegion b(std::move(a));
        EXPECT_FALSE(a.valid());  // NOLINT(bugprone-use-after-move,clang-analyzer-cplusplus.Move):
                                  // the moved-from state is what is tested
        ASSERT_TRUE(b.valid());
        ASSERT_TRUE(b.telemetry().try_push(event(3)));

        SharedRegion c;
        c = std::move(b);
        EXPECT_FALSE(b.valid());  // NOLINT(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
        TelemetryEvent got{};
        ASSERT_TRUE(c.telemetry().try_pop(&got));
        EXPECT_EQ(got.sequence, 3U);
    }
    SharedRegion probe;
    EXPECT_EQ(SharedRegion::attach(name.c_str(), &probe).status, OpenStatus::kNotFound)
        << "the last owner removed the name";
}

TEST(ShmRegion, StatusNamesAreDistinct) {
    const OpenStatus all[] = {OpenStatus::kOk,
                              OpenStatus::kBadName,
                              OpenStatus::kBadParams,
                              OpenStatus::kAlreadyExists,
                              OpenStatus::kNotFound,
                              OpenStatus::kNotReady,
                              OpenStatus::kInvalidRegion,
                              OpenStatus::kLayoutMismatch,
                              OpenStatus::kSystemError};
    for (const OpenStatus a : all) {
        EXPECT_STRNE(to_string(a), "unknown");
        for (const OpenStatus b : all) {
            if (a != b) {
                EXPECT_STRNE(to_string(a), to_string(b));
            }
        }
    }
}

namespace {

// Runs `body` in a child process and returns its exit status, or -1 if it did
// not exit normally. The body must not use gtest: a failed assertion in a child
// would only be lost with it, so failures are reported through the exit code.
template <typename Body> int run_in_child(Body body) {
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::_exit(body());
    }
    int wstatus = 0;
    if (pid < 0 || ::waitpid(pid, &wstatus, 0) != pid || !WIFEXITED(wstatus)) {
        return -1;
    }
    return WEXITSTATUS(wstatus);
}

}  // namespace

// The point of all of this: two real processes, and a side that restarts.
TEST(ShmRegionProcesses, TwoProcessesExchangeDataAndASideCanRestart) {
    const std::string name = unique_name();
    SharedRegion parent;
    ASSERT_TRUE(SharedRegion::create(name.c_str(), defaults(), &parent).ok());

    Command command{};
    command.id = 1234;
    ASSERT_TRUE(parent.commands().try_push(command));

    // First incarnation of the "web" side: takes the command, sends 50 events
    // and a status, then dies.
    const int first = run_in_child([&]() -> int {
        SharedRegion child;
        if (!SharedRegion::attach(name.c_str(), &child, 2000).ok()) {
            return 10;
        }
        Command got{};
        if (!child.commands().try_pop(&got) || got.id != 1234U) {
            return 11;
        }
        for (std::uint32_t i = 0; i < 50; ++i) {
            if (!child.telemetry().try_push(event(i))) {
                return 12;
            }
        }
        Status s{};
        s.cycle_count = 1000;
        child.status().publish(s);
        return 0;
    });
    EXPECT_EQ(first, 0);

    // The second incarnation continues the stream; nothing was lost with the
    // first, because everything it had written lives in the region.
    const int second = run_in_child([&]() -> int {
        SharedRegion child;
        if (!SharedRegion::attach(name.c_str(), &child, 2000).ok()) {
            return 20;
        }
        for (std::uint32_t i = 50; i < 100; ++i) {
            if (!child.telemetry().try_push(event(i))) {
                return 21;
            }
        }
        return 0;
    });
    EXPECT_EQ(second, 0);

    for (std::uint32_t i = 0; i < 100; ++i) {
        TelemetryEvent got{};
        ASSERT_TRUE(parent.telemetry().try_pop(&got)) << "event " << i;
        EXPECT_EQ(got.sequence, i);
        EXPECT_EQ(got.value, static_cast<std::int64_t>(i));
    }
    TelemetryEvent extra{};
    EXPECT_FALSE(parent.telemetry().try_pop(&extra));

    Status status{};
    ASSERT_TRUE(parent.status().try_read(&status));
    EXPECT_EQ(status.cycle_count, 1000U);
}

// Producer and consumer in different processes at the same time, over the ring
// that lives in the shared mapping.
TEST(ShmRegionProcesses, ARingFilledByAnotherProcessIsReadInOrderWhileItRuns) {
    constexpr std::uint32_t kEvents = 100000;
    const std::string name          = unique_name();
    CreateOptions options;
    options.layout.telemetry_slots = 256;
    SharedRegion parent;
    ASSERT_TRUE(SharedRegion::create(name.c_str(), options, &parent).ok());

    const pid_t pid = ::fork();
    if (pid == 0) {
        SharedRegion child;
        if (!SharedRegion::attach(name.c_str(), &child, 2000).ok()) {
            ::_exit(30);
        }
        for (std::uint32_t i = 0; i < kEvents; ++i) {
            while (!child.telemetry().try_push(event(i))) {
                ::sched_yield();
            }
        }
        ::_exit(0);
    }
    ASSERT_GT(pid, 0);

    std::uint32_t next  = 0;
    bool in_order       = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (next < kEvents && std::chrono::steady_clock::now() < deadline) {
        TelemetryEvent got{};
        if (parent.telemetry().try_pop(&got)) {
            in_order =
                in_order && got.sequence == next && got.value == static_cast<std::int64_t>(next);
            ++next;
        } else {
            ::sched_yield();
        }
    }
    int wstatus = 0;
    ASSERT_EQ(::waitpid(pid, &wstatus, 0), pid);
    EXPECT_TRUE(WIFEXITED(wstatus));
    EXPECT_EQ(WEXITSTATUS(wstatus), 0);
    EXPECT_TRUE(in_order);
    EXPECT_EQ(next, kEvents);
}
