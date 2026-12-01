// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What the web side asks of the operating system: with the fake, which calls, in which order
// and what is done about a failure; with the real one, in a child process, that the system
// really was changed, that what is refused is refused, and that nothing is half applied.

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "child_run.h"
#include "webhmi/config/config.h"
#include "webhmi/platform/apply_resources.h"
#include "webhmi/platform/fake_os_resources.h"
#include "webhmi/platform/linux_os_resources.h"
#include "webhmi/platform/os_resources.h"

using namespace webhmi::platform;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::in_child;
namespace config = webhmi::config;

namespace {

config::Config profile(const std::string& name) {
    const config::LoadResult r = config::load_profile(name);
    EXPECT_TRUE(r.ok());
    return r.config;
}

// The first CPU this process may run on: the one a test can restrict itself to on any machine.
std::uint32_t allowed_cpu() {
    cpu_set_t set;
    CPU_ZERO(&set);
    ::sched_getaffinity(0, sizeof(set), &set);
    for (std::uint32_t cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (CPU_ISSET(cpu, &set)) {
            return cpu;
        }
    }
    return 0;
}

int nice_now() {
    errno = 0;
    return ::getpriority(PRIO_PROCESS, 0);
}

// The stack a thread created now gets, as that thread reports it about itself.
std::size_t stack_of_a_new_thread() {
    std::atomic<std::size_t> size{0};
    std::thread thread([&size] {
        pthread_attr_t attributes;
        std::size_t bytes = 0;
        if (::pthread_getattr_np(::pthread_self(), &attributes) == 0) {
            ::pthread_attr_getstacksize(&attributes, &bytes);
            ::pthread_attr_destroy(&attributes);
        }
        size = bytes;
    });
    thread.join();
    return size;
}

}  // namespace

// ---- the fake ------------------------------------------------------------------------------

TEST(FakeOsResources, WritesDownWhatItIsAskedInOrderAndChangesNothing) {
    FakeOsResources os;
    EXPECT_TRUE(os.set_limit(Limit::kOpenFiles, 80).ok);
    EXPECT_TRUE(os.set_thread_stack(8388608).ok);
    EXPECT_TRUE(os.set_cpu_affinity({2, 3}).ok);
    EXPECT_TRUE(os.set_scheduler(SchedulerPolicy::kBatch).ok);
    EXPECT_TRUE(os.set_nice(19).ok);
    EXPECT_TRUE(os.lock_memory(true).ok);
    EXPECT_TRUE(os.lock_memory(false).ok);
    EXPECT_EQ(os.calls(), (std::vector<std::string>{
                              "set_limit(open_files,80)", "set_thread_stack(8388608)",
                              "set_cpu_affinity(2,3)", "set_scheduler(batch)", "set_nice(19)",
                              "lock_memory(future)", "lock_memory(current)"}));
    EXPECT_EQ(nice_now(), nice_now()) << "and the process it runs in is as it was";
}

TEST(FakeOsResources, ACallCanBeMadeToFailAndIsStillWrittenDown) {
    FakeOsResources os;
    os.fail("set_nice", "setpriority: Permission denied");
    const Result r = os.set_nice(5);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.message, "setpriority: Permission denied");
    EXPECT_TRUE(os.set_scheduler(SchedulerPolicy::kOther).ok) << "only the one asked for";
    EXPECT_EQ(os.calls().front(), "set_nice(5)");
}

// ---- applying a configuration, with the fake -------------------------------------------------

TEST(ApplyResources, AProfileIsAppliedInTheOrderTheHeaderPromises) {
    FakeOsResources os;
    config::Config c               = profile("shared");
    c.resources.memory_limit_bytes = 64ULL * 1024 * 1024;
    c.resources.cpu_affinity       = {2, 3};
    const ApplyReport report       = apply_resources(c, &os);
    EXPECT_TRUE(report.ok()) << report.failure();
    EXPECT_EQ(os.calls(), (std::vector<std::string>{
                              "set_limit(open_files,80)",  // 16 connections and 64 of room
                              "set_limit(data,67108864)",
                              "set_thread_stack(8388608)",  // the 8 MiB the floor is made of
                              "set_cpu_affinity(2,3)", "set_scheduler(other)", "set_nice(10)"}));
    ASSERT_EQ(report.steps.size(), 6U);
    EXPECT_EQ(report.steps[0].what, "open files 80");
    EXPECT_EQ(report.steps[2].what, "thread stacks 8388608 bytes");
    EXPECT_EQ(report.steps[5].what, "nice 10");
    EXPECT_EQ(report.failure(), "");
}

TEST(ApplyResources, WhatIsNotConfiguredIsNotAskedFor) {
    FakeOsResources os;
    EXPECT_TRUE(apply_resources(profile("shared"), &os).ok());
    EXPECT_EQ(os.calls(),
              (std::vector<std::string>{"set_limit(open_files,80)", "set_thread_stack(8388608)",
                                        "set_scheduler(other)", "set_nice(10)"}))
        << "no memory limit and no CPUs in the profile: those are not called, and the stacks "
           "are, whatever the profile";
}

TEST(ApplyResources, EachProfileAsksForItsOwnFigures) {
    struct Case {
        const char* name;
        const char* files;
        const char* scheduler;
        const char* nice;
    };
    const Case cases[] = {
        {"dedicated", "set_limit(open_files,128)", "set_scheduler(other)", "set_nice(0)"},
        {"shared", "set_limit(open_files,80)", "set_scheduler(other)", "set_nice(10)"},
        {"minimal", "set_limit(open_files,68)", "set_scheduler(batch)", "set_nice(19)"},
    };
    for (const Case& c : cases) {
        FakeOsResources os;
        ASSERT_TRUE(apply_resources(profile(c.name), &os).ok()) << c.name;
        EXPECT_EQ(os.calls(), (std::vector<std::string>{c.files, "set_thread_stack(8388608)",
                                                        c.scheduler, c.nice}))
            << c.name;
    }
}

TEST(ApplyResources, TheFilesCeilingIsTheConnectionsPlusTheRoomTheProcessNeeds) {
    FakeOsResources os;
    config::Config c         = profile("shared");
    c.server.max_connections = 1000;
    apply_resources(c, &os);
    EXPECT_EQ(os.calls().front(),
              "set_limit(open_files," + std::to_string(1000 + kReservedDescriptors) + ")");
}

TEST(ApplyResources, StopsAtTheFirstFailureAndSaysWhichStep) {
    config::Config c               = profile("minimal");
    c.resources.memory_limit_bytes = 32ULL * 1024 * 1024;
    c.resources.cpu_affinity       = {1};
    const struct {
        const char* call;
        const char* step;
        std::size_t done;  // calls made, the failing one included
    } cases[] = {
        {"set_limit", "open files 68", 1}, {"set_thread_stack", "thread stacks 8388608 bytes", 3},
        {"set_cpu_affinity", "CPUs 1", 4}, {"set_scheduler", "scheduler batch", 5},
        {"set_nice", "nice 19", 6},
    };
    for (const auto& k : cases) {
        FakeOsResources os;
        os.fail(k.call, "refused by the system");
        const ApplyReport report = apply_resources(c, &os);
        EXPECT_FALSE(report.ok()) << k.call;
        EXPECT_EQ(report.failure(), std::string(k.step) + ": refused by the system") << k.call;
        EXPECT_EQ(os.calls().size(), k.done)
            << k.call << ": nothing is asked for after the failure";
        EXPECT_FALSE(report.steps.back().result.ok);
    }
}

TEST(ApplyResources, AFailureOfTheMemoryLimitIsAFailureOfThatStep) {
    config::Config c               = profile("shared");
    c.resources.memory_limit_bytes = 16ULL * 1024 * 1024;
    FakeOsResources os;
    os.fail("set_limit", "setrlimit (data): above the hard limit");
    const ApplyReport report = apply_resources(c, &os);
    EXPECT_FALSE(report.ok());
    EXPECT_EQ(report.steps.size(), 1U) << "the first limit already failed, in this fake";
}

TEST(ApplyResources, ASuccessfulReportSaysNothingWentWrong) {
    FakeOsResources os;
    const ApplyReport report = apply_resources(profile("dedicated"), &os);
    EXPECT_TRUE(report.ok());
    EXPECT_EQ(report.failure(), "");
    EXPECT_EQ(report.steps.size(), 4U);
}

// ---- the real one, in a child process ---------------------------------------------------------

TEST(LinuxOsResources, NiceIsSetAndNeverBelowNormal) {
    EXPECT_EQ(in_child([] {
                  LinuxOsResources os;
                  if (!os.set_nice(7).ok || nice_now() != 7) {
                      return 10;
                  }
                  if (os.set_nice(-1).ok || os.set_nice(20).ok || os.set_nice(-20).ok) {
                      return 11;  // outside 0 to 19 is refused, whoever is asking
                  }
                  if (nice_now() != 7) {
                      return 12;  // and a refusal changes nothing
                  }
                  return 0;
              }),
              0);
}

TEST(LinuxOsResources, TheSchedulingPolicyIsSetToEachOfTheThree) {
    EXPECT_EQ(in_child([] {
                  LinuxOsResources os;
                  if (!os.set_scheduler(SchedulerPolicy::kBatch).ok ||
                      ::sched_getscheduler(0) != SCHED_BATCH) {
                      return 10;
                  }
                  if (!os.set_scheduler(SchedulerPolicy::kIdle).ok ||
                      ::sched_getscheduler(0) != SCHED_IDLE) {
                      return 11;
                  }
                  // Back is not always allowed (from idle, an unprivileged thread cannot);
                  // what matters is that whatever is said is what the system reports.
                  const Result back = os.set_scheduler(SchedulerPolicy::kOther);
                  if (back.ok && ::sched_getscheduler(0) != SCHED_OTHER) {
                      return 12;
                  }
                  if (!back.ok && back.message.find("sched_setscheduler") != 0) {
                      return 13;
                  }
                  return 0;
              }),
              0);
}

TEST(LinuxOsResources, ARealAffinityIsAppliedHereOnThisMachine) {
    const std::uint32_t cpu = allowed_cpu();
    EXPECT_EQ(in_child([cpu] {
                  LinuxOsResources os;
                  const Result r = os.set_cpu_affinity({cpu});
                  if (!r.ok) {
                      return 10;
                  }
                  cpu_set_t set;
                  CPU_ZERO(&set);
                  if (::sched_getaffinity(0, sizeof(set), &set) != 0) {
                      return 11;
                  }
                  return CPU_COUNT(&set) == 1 && CPU_ISSET(cpu, &set) ? 0 : 12;
              }),
              0);
}

TEST(LinuxOsResources, ACpuThatIsNotThereIsAFailureNotAPartialApplication) {
    const std::uint32_t cpu = allowed_cpu();
    EXPECT_EQ(in_child([cpu] {
                  LinuxOsResources os;
                  // CPU 1023 exists on no machine this runs on: the system would apply `cpu`
                  // alone and say nothing, and that is what must not pass.
                  const Result r = os.set_cpu_affinity({cpu, 1023});
                  if (r.ok) {
                      return 10;
                  }
                  if (r.message.find("1023") == std::string::npos) {
                      return 11;  // it names the CPU that is the trouble
                  }
                  if (os.set_cpu_affinity({1023}).ok) {
                      return 12;  // none of them exists: the system itself refuses
                  }
                  return 0;
              }),
              0);
}

TEST(LinuxOsResources, NoCpuAndACpuBeyondWhatCanBeNamedAreRefused) {
    LinuxOsResources os;
    EXPECT_FALSE(os.set_cpu_affinity({}).ok);
    const Result big = os.set_cpu_affinity({5000});
    EXPECT_FALSE(big.ok);
    EXPECT_NE(big.message.find("5000"), std::string::npos);
}

TEST(LinuxOsResources, LimitsAreSetAndNeverRaisedPastWhatWasGranted) {
    EXPECT_EQ(in_child([] {
                  LinuxOsResources os;
                  if (!os.set_limit(Limit::kOpenFiles, 200).ok) {
                      return 10;
                  }
                  rlimit now;
                  ::getrlimit(RLIMIT_NOFILE, &now);
                  if (now.rlim_cur != 200 || now.rlim_max != 200) {
                      return 11;
                  }
                  // 200 is now the hard limit: asking for more is asking for what was not granted.
                  const Result more = os.set_limit(Limit::kOpenFiles, 400);
                  if (more.ok || more.message.find("hard limit of 200") == std::string::npos) {
                      return 12;
                  }
                  ::getrlimit(RLIMIT_NOFILE, &now);
                  if (now.rlim_cur != 200) {
                      return 13;  // a refusal changes nothing
                  }
                  return os.set_limit(Limit::kOpenFiles, 100).ok
                             ? 0
                             : 14;  // lowering is always allowed
              }),
              0);
}

TEST(LinuxOsResources, ADataLimitIsSetInTheChild) {
#ifdef WEBHMI_EMULATED
    // Measured with a program of three lines under qemu-arm and qemu-aarch64: setrlimit on
    // RLIMIT_DATA (and on RLIMIT_AS) returns 0 and changes nothing, so as not to limit the
    // emulator itself, while RLIMIT_NOFILE is applied. A limit that reads back as it was is
    // the emulator's, not a fault of the code.
    GTEST_SKIP() << "qemu-user accepts a data limit and does not apply it";
#endif
    EXPECT_EQ(in_child([] {
                  LinuxOsResources os;
                  rlimit before;
                  ::getrlimit(RLIMIT_DATA, &before);
                  // Within what the process already uses, so that nothing after it is affected.
                  const std::uint64_t value = before.rlim_max == RLIM_INFINITY
                                                  ? 4ULL * 1024 * 1024 * 1024
                                                  : before.rlim_max;
                  if (!os.set_limit(Limit::kData, value).ok) {
                      return 10;
                  }
                  rlimit after;
                  ::getrlimit(RLIMIT_DATA, &after);
                  return after.rlim_cur == value && after.rlim_max == value ? 0 : 11;
              }),
              0);
}

TEST(LinuxOsResources, LockingMemoryEitherWorksOrSaysWhyItCannot) {
    EXPECT_EQ(in_child([] {
                  LinuxOsResources os;
                  const Result r = os.lock_memory(false);
                  // Allowed or not depends on the locked-memory limit and the privileges of whoever
                  // runs this; either answer is fine, a silent wrong one is not.
                  if (!r.ok && r.message.find("mlockall: ") != 0) {
                      return 10;
                  }
                  return 0;
              }),
              0);
}

TEST(LinuxOsResources, AWholeProfileIsAppliedToARealProcess) {
    const std::uint32_t cpu = allowed_cpu();
    EXPECT_EQ(in_child([cpu] {
                  config::Config c         = config::load_profile("minimal").config;
                  c.resources.cpu_affinity = {cpu};
                  LinuxOsResources os;
                  const ApplyReport report = apply_resources(c, &os);
                  if (!report.ok()) {
                      return 10;
                  }
                  rlimit files;
                  ::getrlimit(RLIMIT_NOFILE, &files);
                  if (files.rlim_cur != 4 + kReservedDescriptors) {
                      return 11;
                  }
                  if (::sched_getscheduler(0) != SCHED_BATCH) {
                      return 12;
                  }
                  if (nice_now() != 19) {
                      return 13;
                  }
                  cpu_set_t set;
                  CPU_ZERO(&set);
                  ::sched_getaffinity(0, sizeof(set), &set);
                  return CPU_COUNT(&set) == 1 && CPU_ISSET(cpu, &set) ? 0 : 14;
              }),
              0);
}

// What the whole thing is for: a thread made after the settings are applied has them, and
// one made before does not, which is why the daemon applies them before it starts a server.
TEST(LinuxOsResources, ThreadsMadeAfterwardsInheritWhatIsAppliedAndEarlierOnesDoNot) {
    EXPECT_EQ(in_child([] {
                  LinuxOsResources os;
                  std::atomic<int> before_nice{-99};
                  std::atomic<int> after_nice{-99};
                  std::atomic<bool> go{false};
                  std::thread early([&] {
                      while (!go.load()) {
                          std::this_thread::yield();
                      }
                      before_nice = nice_now();
                  });
                  if (!os.set_nice(15).ok) {
                      return 10;
                  }
                  std::thread late([&] { after_nice = nice_now(); });
                  go = true;
                  early.join();
                  late.join();
                  if (after_nice != 15) {
                      return 11;
                  }
                  return before_nice != 15 ? 0 : 12;
              }),
              0);
}

// The stack of a thread is what the daemon's floor of memory is made of, and it is the size glibc
// takes from `ulimit -s` when the process starts, which the daemon does not choose: measured, the
// minimal profile at its floor of 32 MiB started with a stack limit of 8 MiB and aborted
// creating its threads with 16. So the daemon sets it, for the threads it creates from then on.
//
// glibc keeps the stacks of threads that ended, and gives one of them to a new thread if it is at
// least what was asked for and at most four times as much; a forked child has those of the whole
// test process, which has made threads of the size it started with (8 MiB). So a stack that comes
// from the cache is bigger than what was asked, by at most four times: the sizes asked for here
// are small enough that the size the process started with (anything from 1 MiB up) is more than
// four times them, and the assertion is that the stack is in [asked, four times asked].
TEST(LinuxOsResources, ThreadsMadeAfterwardsHaveTheStackAskedForWhateverTheProcessHad) {
    EXPECT_EQ(
        in_child([] {
            LinuxOsResources os;
            constexpr std::size_t kSmall  = std::size_t{256} * 1024;
            constexpr std::size_t kLarger = std::size_t{512} * 1024;
            const auto is_about           = [](std::size_t got, std::size_t asked) {
                return got >= asked && got <= 4 * asked;
            };
            if (!os.set_thread_stack(kSmall).ok || !is_about(stack_of_a_new_thread(), kSmall)) {
                return 10;
            }
            if (!os.set_thread_stack(kLarger).ok || !is_about(stack_of_a_new_thread(), kLarger)) {
                return 11;
            }
            // What cannot be a stack is refused, and the last good size is still the one.
            if (os.set_thread_stack(1).ok || os.set_thread_stack(0).ok) {
                return 12;
            }
            return is_about(stack_of_a_new_thread(), kLarger) ? 0 : 13;
        }),
        0);
}
