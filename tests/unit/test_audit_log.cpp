// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The record of who asked what (docs/adr/0008, section 6): what a line says, what is kept, and
// above all what happens when the disk does not keep up: a request is never made to wait, and a
// hole in the record is visible in it.

#include "webhmi/audit/audit_log.h"

#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include "temp_tree.h"
#include "webhmi/http/audit.h"
#include "webhmi/http/types.h"

using namespace webhmi;         // NOLINT(google-build-using-namespace)
using namespace webhmi::audit;  // NOLINT(google-build-using-namespace)

namespace {

using json = nlohmann::json;

// What the log wrote, kept whole, and what it was asked to do about it.
class MemoryOutput final : public IAuditOutput {
public:
    bool write(std::string_view lines) override {
        std::unique_lock<std::mutex> lock(mutex_);
        ++calls_;
        entered_.notify_all();
        released_cv_.wait(lock, [this] { return !blocked_; });
        if (fail_next_ > 0 || fail_always_) {
            if (fail_next_ > 0) {
                --fail_next_;
            }
            ++failed_;
            entered_.notify_all();
            return false;
        }
        text_.append(lines);
        return true;
    }

    void block() {
        const std::lock_guard<std::mutex> lock(mutex_);
        blocked_ = true;
    }
    void release() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            blocked_ = false;
        }
        released_cv_.notify_all();
    }
    void fail_next(int n) {
        const std::lock_guard<std::mutex> lock(mutex_);
        fail_next_ = n;
    }
    void fail_always(bool on) {
        const std::lock_guard<std::mutex> lock(mutex_);
        fail_always_ = on;
    }
    // Waits until write() has been called `n` times (blocked or not).
    bool wait_calls(int n) {
        std::unique_lock<std::mutex> lock(mutex_);
        return entered_.wait_for(lock, std::chrono::seconds(10), [&] { return calls_ >= n; });
    }
    bool wait_failed(int n) {
        std::unique_lock<std::mutex> lock(mutex_);
        return entered_.wait_for(lock, std::chrono::seconds(10), [&] { return failed_ >= n; });
    }
    int calls() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }
    std::string text() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return text_;
    }
    std::vector<json> lines() const {
        std::vector<json> out;
        std::istringstream in(text());
        std::string line;
        while (std::getline(in, line)) {
            out.push_back(json::parse(line));  // every line is a document of its own
        }
        return out;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable entered_;
    std::condition_variable released_cv_;
    std::string text_;
    bool blocked_     = false;
    bool fail_always_ = false;
    int fail_next_    = 0;
    int calls_        = 0;
    int failed_       = 0;
};

http::AuditEvent request(http::Method method, const std::string& path, int status,
                         const std::string& user = std::string()) {
    http::AuditEvent e;
    e.remote_address = "10.0.0.7";
    e.method         = method;
    e.path           = path;
    e.status         = status;
    e.duration_us    = 1234;
    e.user           = user;
    return e;
}

// 2026-12-03T10:15:00.123Z
constexpr std::int64_t kT0 = 1796292900123LL;

AuditLog::WallClock fixed_clock() {
    return [] { return kT0; };
}

AuditOptions options(bool all = false, std::size_t queue = 64) {
    AuditOptions o;
    o.all_requests  = all;
    o.queue_entries = queue;
    o.retry_ms      = 5;
    return o;
}

std::string file_text(const std::filesystem::path& path) {
    const std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

}  // namespace

// ---- what a line says -------------------------------------------------------------------

TEST(AuditLog, ALineSaysWhenWhoWhatAndWhatCameOfIt) {
    MemoryOutput out;
    AuditLog log(&out, options(), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kPost, "/api/v1/auth/login", 200, "ana"));
    log.stop();

    const auto lines = out.lines();
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0].at("seq"), 1);
    EXPECT_EQ(lines[0].at("ts"), "2026-12-03T10:15:00.123Z");
    EXPECT_EQ(lines[0].at("type"), "request");
    EXPECT_EQ(lines[0].at("addr"), "10.0.0.7");
    EXPECT_EQ(lines[0].at("method"), "POST");
    EXPECT_EQ(lines[0].at("path"), "/api/v1/auth/login");
    EXPECT_EQ(lines[0].at("status"), 200);
    EXPECT_EQ(lines[0].at("user"), "ana");
    EXPECT_EQ(lines[0].at("us"), 1234);
    EXPECT_EQ(lines[0].size(), 9U) << "nothing else: no body, no header, no query";
}

TEST(AuditLog, TheSequenceGoesUpByOneForEveryLine) {
    MemoryOutput out;
    AuditLog log(&out, options(), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    for (int i = 0; i < 5; ++i) {
        log.record(request(http::Method::kPost, "/x", 200));
    }
    log.stop();
    const auto lines = out.lines();
    ASSERT_EQ(lines.size(), 5U);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        EXPECT_EQ(lines[i].at("seq"), static_cast<int>(i) + 1);
    }
}

TEST(AuditLog, WhatAClientSentCannotEndTheLineOrQuoteTheString) {
    MemoryOutput out;
    AuditLog log(&out, options(), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    const std::string hostile = std::string("/a\"b\\c\nd\re\tf\0g", 14) + "\xc3\xa9" + "\x7f";
    log.record(request(http::Method::kPost, hostile, 404, R"(ana","user":"root)"));
    log.stop();

    const std::string text = out.text();
    EXPECT_EQ(std::count(text.begin(), text.end(), '\n'), 1) << "one record, one line";
    for (const char c : text.substr(0, text.size() - 1)) {
        const auto u = static_cast<unsigned char>(c);
        EXPECT_TRUE(u >= 0x20 && u < 0x7f) << "the record is printable ASCII";
    }
    const auto lines = out.lines();
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0].at("user"), R"(ana","user":"root)") << "a quote is data, not syntax";
    EXPECT_EQ(lines[0].count("user"), 1U);
    // What comes back is what was sent, byte for byte as Latin-1 code points.
    const std::string path = lines[0].at("path");
    EXPECT_NE(path.find("\"b\\c\nd\re\tf"), std::string::npos);
}

TEST(AuditLog, ATimeBeforeTheEpochIsTheEpochAndNotGarbage) {
    MemoryOutput out;
    AuditLog log(&out, options(), [] { return std::int64_t{-5}; });
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kPost, "/x", 200));
    log.stop();
    EXPECT_EQ(out.lines().at(0).at("ts"), "1970-01-01T00:00:00.000Z");
}

// ---- what is kept -----------------------------------------------------------------------

TEST(AuditLog, ByDefaultTheChangesAndTheRefusalsAreKept) {
    MemoryOutput out;
    AuditLog log(&out, options(false), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kGet, "/api/v1/status", 200));   // skipped
    log.record(request(http::Method::kHead, "/api/v1/status", 200));  // skipped
    log.record(request(http::Method::kGet, "/api/v1/status", 304));   // skipped
    log.record(request(http::Method::kGet, "/api/v1/status", 500));   // skipped: not a refusal
    log.record(request(http::Method::kGet, "/api/v1/status", 401));   // refusal
    log.record(request(http::Method::kGet, "/x", 403));               // refusal
    log.record(request(http::Method::kGet, "/x", 429));               // refusal
    log.record(request(http::Method::kGet, "/x", 431));               // refusal
    log.record(request(http::Method::kPost, "/api/v1/auth/logout", 200));
    log.record(request(http::Method::kPut, "/x", 404));
    log.record(request(http::Method::kDelete, "/x", 200));
    log.stop();

    EXPECT_EQ(out.lines().size(), 7U);
    EXPECT_EQ(log.counters().skipped, 4U);
    EXPECT_EQ(log.counters().queued, 7U);
    EXPECT_EQ(log.counters().written, 7U);
}

TEST(AuditLog, WithAllEveryRequestIsKept) {
    MemoryOutput out;
    AuditLog log(&out, options(true), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kGet, "/api/v1/status", 200));
    log.record(request(http::Method::kHead, "/", 200));
    log.stop();
    EXPECT_EQ(out.lines().size(), 2U);
    EXPECT_EQ(log.counters().skipped, 0U);
}

TEST(AuditLog, ACommandIsAlwaysKeptWithWhatCameOfIt) {
    MemoryOutput out;
    AuditLog log(&out, options(false), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    CommandAudit c;
    c.user           = "ana";
    c.remote_address = "10.0.0.7";
    c.id             = 5;
    c.type           = "set_mode";
    c.argument       = -2;
    c.result         = "sent";
    log.record_command(c);
    log.stop();

    const auto lines = out.lines();
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0].at("type"), "command");
    EXPECT_EQ(lines[0].at("user"), "ana");
    EXPECT_EQ(lines[0].at("addr"), "10.0.0.7");
    EXPECT_EQ(lines[0].at("id"), 5);
    EXPECT_EQ(lines[0].at("cmd"), "set_mode");
    EXPECT_EQ(lines[0].at("arg"), -2);
    EXPECT_EQ(lines[0].at("result"), "sent");
}

TEST(AuditLog, StoppingWritesWhatIsQueuedAndAfterwardsNothingIsTaken) {
    MemoryOutput out;
    AuditLog log(&out, options(), fixed_clock());
    out.block();  // the writer cannot get anywhere until stop() is already waiting for it
    ASSERT_TRUE(log.start(nullptr));
    for (int i = 0; i < 10; ++i) {
        log.record(request(http::Method::kPost, "/x", 200));
    }
    std::thread releaser([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        out.release();
    });
    log.stop();
    releaser.join();
    EXPECT_EQ(out.lines().size(), 10U)
        << "a line that was accepted is written before stop() returns";

    log.record(request(http::Method::kPost, "/late", 200));
    EXPECT_EQ(log.counters().dropped, 1U) << "after stop() nothing is taken, and it is counted";
    log.stop();  // and it is safe to repeat
}

TEST(AuditLog, CanBeStartedAgainAfterItWasStopped) {
    MemoryOutput out;
    AuditLog log(&out, options(), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kPost, "/one", 200));
    log.stop();
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kPost, "/two", 200));
    log.stop();
    const auto lines = out.lines();
    ASSERT_GE(lines.size(), 2U);
    EXPECT_EQ(lines.front().at("path"), "/one");
    EXPECT_EQ(lines.back().at("path"), "/two");
}

// ---- a disk that does not keep up -------------------------------------------------------

TEST(AuditLog, ARequestIsNeverMadeToWaitForADiskThatIsNotAnswering) {
    MemoryOutput out;
    AuditLog log(&out, options(false, 16), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    out.block();

    log.record(request(http::Method::kPost, "/first", 200));
    ASSERT_TRUE(out.wait_calls(1)) << "the writer took it and is stuck in the output";

    // Everything that follows must return at once, though nothing is being written.
    const auto before = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) {
        log.record(request(http::Method::kPost, "/queued", 200));
    }
    const auto spent = std::chrono::steady_clock::now() - before;
    EXPECT_LT(spent, std::chrono::seconds(5)) << "a thousand calls with the disk stuck";

    EXPECT_EQ(log.counters().queued, 17U) << "the first, and the 16 that fit";
    EXPECT_EQ(log.counters().dropped, 984U);
    EXPECT_EQ(log.counters().written, 0U);

    out.release();
    log.stop();

    // The record says that it has a hole and how big.
    const auto lines = out.lines();
    ASSERT_EQ(lines.size(), 18U) << "17 events and the line that says what was lost";
    EXPECT_EQ(lines.back().at("type"), "gap");
    EXPECT_EQ(lines.back().at("dropped"), 984);
    EXPECT_EQ(log.counters().written, 18U);
}

TEST(AuditLog, WhatTheDiskRefusedIsReportedByTheNextLineThatIsWritten) {
    MemoryOutput out;
    AuditLog log(&out, options(), fixed_clock());
    out.fail_next(1);
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kPost, "/lost", 200));
    ASSERT_TRUE(out.wait_failed(1));
    // `wait_failed` returns from inside the write that failed: the log has not yet counted it, and
    // a stop that comes before it has makes the writer leave with what is queued (it does not wait
    // for a disk that failed). The next event is only sent once the failure is on the books.
    for (int i = 0; i < 5000 && log.counters().write_failures == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(log.counters().write_failures, 1U);
    log.record(request(http::Method::kPost, "/kept", 200));
    log.stop();

    const auto lines = out.lines();
    ASSERT_GE(lines.size(), 2U);
    int events            = 0;
    std::int64_t reported = 0;
    for (const json& line : lines) {
        if (line.at("type") == "request") {
            ++events;
            EXPECT_EQ(line.at("path"), "/kept");
        } else {
            EXPECT_EQ(line.at("type"), "gap");
            reported += line.at("dropped").get<std::int64_t>();
        }
    }
    EXPECT_EQ(events, 1);
    EXPECT_EQ(reported, 1) << "the one that could not be written is accounted for";
    EXPECT_EQ(log.counters().write_failures, 1U);
    // The sequence jumps over the line that was lost, which is a second way to see it.
    EXPECT_GT(lines.front().at("seq").get<int>(), 1);
}

TEST(AuditLog, EveryEventIsEitherWrittenOrAccountedForWhateverTheTiming) {
    MemoryOutput out;
    AuditLog log(&out, options(false, 32), fixed_clock());
    out.fail_next(3);
    ASSERT_TRUE(log.start(nullptr));
    constexpr int kEvents = 500;
    for (int i = 0; i < kEvents; ++i) {
        log.record(request(http::Method::kPost, "/x", 200));
        if (i % 50 == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    log.stop();

    std::int64_t events = 0;
    std::int64_t gaps   = 0;
    for (const json& line : out.lines()) {
        if (line.at("type") == "request") {
            ++events;
        } else {
            gaps += line.at("dropped").get<std::int64_t>();
        }
    }
    EXPECT_EQ(events + gaps, kEvents) << "nothing disappears without a line that says so";
}

TEST(AuditLog, StoppingDoesNotWaitForADiskThatNeverComesBack) {
    MemoryOutput out;
    out.fail_always(true);
    AuditOptions o = options();
    o.retry_ms     = 60000;  // far longer than this test may take
    AuditLog log(&out, o, fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kPost, "/x", 200));
    ASSERT_TRUE(out.wait_failed(1));

    const auto before = std::chrono::steady_clock::now();
    log.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::seconds(5));
    EXPECT_EQ(log.counters().write_failures, 1U);
}

TEST(AuditLog, AFailingDiskIsTriedOnceEveryRetryAndNotInABusyLoop) {
    MemoryOutput out;
    out.fail_always(true);
    AuditOptions o = options();
    o.retry_ms     = 100;
    AuditLog log(&out, o, fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kPost, "/x", 200));
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    log.stop();
    // The first try, then one every 100 ms: about five, and certainly not thousands.
    EXPECT_GE(out.calls(), 1);
    EXPECT_LE(out.calls(), 8);
}

TEST(AuditLog, ALogWithoutAnOutputDropsWhatItIsGivenAndSaysNothingElse) {
    AuditLog log(nullptr, options(), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    log.record(request(http::Method::kPost, "/x", 200));
    log.stop();
    EXPECT_EQ(log.counters().written, 0U);
    EXPECT_EQ(log.counters().write_failures, 1U);
}

TEST(AuditLog, ManyThreadsRecordingAtOnceLoseNothingThatItHadRoomFor) {
    MemoryOutput out;
    AuditLog log(&out, options(false, 4096), fixed_clock());
    ASSERT_TRUE(log.start(nullptr));
    constexpr int kThreads = 8;
    constexpr int kEach    = 200;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&log, t] {
            for (int i = 0; i < kEach; ++i) {
                log.record(request(http::Method::kPost, "/t" + std::to_string(t), 200));
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    log.stop();

    std::int64_t events = 0;
    std::int64_t gaps   = 0;
    std::int64_t last   = 0;
    for (const json& line : out.lines()) {
        EXPECT_EQ(line.at("seq").get<std::int64_t>(), last + 1) << "no number twice, none missing";
        last = line.at("seq").get<std::int64_t>();
        if (line.at("type") == "request") {
            ++events;
        } else {
            gaps += line.at("dropped").get<std::int64_t>();
        }
    }
    EXPECT_EQ(events + gaps, kThreads * kEach);
    const AuditCounters c = log.counters();
    EXPECT_EQ(c.queued + c.dropped, static_cast<std::uint64_t>(kThreads * kEach));
}

// ---- the file ---------------------------------------------------------------------------

namespace {

RotatingFile::Options file_options(const std::filesystem::path& path, std::uint64_t max_bytes,
                                   std::uint32_t keep) {
    RotatingFile::Options o;
    o.path      = path.string();
    o.max_bytes = max_bytes;
    o.keep      = keep;
    return o;
}

}  // namespace

TEST(RotatingFile, IsCreatedClosedToEverybodyButItsOwner) {
    const testing_support::TempTree tree;
    const auto path = tree.site() / "audit.log";
    RotatingFile file(file_options(path, 1000, 2));
    std::string error;
    ASSERT_TRUE(file.open(&error)) << error;
    struct stat st {};
    ASSERT_EQ(::stat(path.c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777U, 0600U);
}

TEST(RotatingFile, AppendsToWhatIsThere) {
    const testing_support::TempTree tree;
    const auto path = tree.site() / "audit.log";
    testing_support::TempTree::write(tree.site(), "audit.log", "old\n");
    {
        RotatingFile file(file_options(path, 1000, 2));
        ASSERT_TRUE(file.open(nullptr));
        ASSERT_TRUE(file.write("new\n"));
    }
    EXPECT_EQ(file_text(path), "old\nnew\n");
}

TEST(RotatingFile, ARotatedFileKeepsTheOldLinesAndTheOldestOneGoes) {
    const testing_support::TempTree tree;
    const auto path = tree.site() / "audit.log";
    RotatingFile file(file_options(path, 20, 2));
    ASSERT_TRUE(file.open(nullptr));
    for (int i = 1; i <= 6; ++i) {
        ASSERT_TRUE(file.write("line-" + std::to_string(i) + "-12345\n"));  // 13 bytes
    }
    // 13 bytes a line and 20 a file: one line to a file.
    EXPECT_EQ(file_text(path), "line-6-12345\n");
    EXPECT_EQ(file_text(path.string() + ".1"), "line-5-12345\n");
    EXPECT_EQ(file_text(path.string() + ".2"), "line-4-12345\n");
    EXPECT_FALSE(std::filesystem::exists(path.string() + ".3")) << "only two are kept";
    EXPECT_EQ(file.rotations(), 5U);
}

TEST(RotatingFile, ABatchBiggerThanTheFileIsStillWrittenWhole) {
    const testing_support::TempTree tree;
    const auto path = tree.site() / "audit.log";
    RotatingFile file(file_options(path, 10, 1));
    ASSERT_TRUE(file.open(nullptr));
    const std::string big(100, 'x');
    ASSERT_TRUE(file.write(big + "\n"));
    EXPECT_EQ(file_text(path), big + "\n") << "a line is not cut to fit";
    ASSERT_TRUE(file.write("next\n"));
    EXPECT_EQ(file_text(path.string() + ".1"), big + "\n");
    EXPECT_EQ(file_text(path), "next\n");
}

TEST(RotatingFile, KeepingNothingTruncatesInsteadOfGrowingForever) {
    const testing_support::TempTree tree;
    const auto path = tree.site() / "audit.log";
    RotatingFile file(file_options(path, 20, 0));
    ASSERT_TRUE(file.open(nullptr));
    ASSERT_TRUE(file.write("0123456789\n"));
    ASSERT_TRUE(file.write("abcdefghij\n"));
    EXPECT_EQ(file_text(path), "abcdefghij\n");
    EXPECT_FALSE(std::filesystem::exists(path.string() + ".1"));
}

TEST(RotatingFile, ASizeThatWasAlreadyThereCountsTowardsTheLimit) {
    const testing_support::TempTree tree;
    const auto path = tree.site() / "audit.log";
    testing_support::TempTree::write(tree.site(), "audit.log", std::string(15, 'a') + "\n");
    RotatingFile file(file_options(path, 20, 1));
    ASSERT_TRUE(file.open(nullptr));
    ASSERT_TRUE(file.write("bbbbbbbbbb\n"));
    EXPECT_EQ(file_text(path.string() + ".1"), std::string(15, 'a') + "\n");
    EXPECT_EQ(file_text(path), "bbbbbbbbbb\n");
}

TEST(RotatingFile, APathThatCannotBeWrittenIsFoundWhenItIsOpened) {
    const testing_support::TempTree tree;
    RotatingFile file(file_options(tree.site() / "missing-dir" / "audit.log", 1000, 2));
    std::string error;
    EXPECT_FALSE(file.open(&error));
    EXPECT_NE(error.find("missing-dir"), std::string::npos) << error;
}

TEST(RotatingFile, ASymbolicLinkInThePlaceOfTheLogIsRefused) {
    const testing_support::TempTree tree;
    testing_support::TempTree::write(tree.outside(), "target", "do not touch\n");
    tree.link_in_site("audit.log", tree.outside() / "target");
    RotatingFile file(file_options(tree.site() / "audit.log", 1000, 2));
    std::string error;
    EXPECT_FALSE(file.open(&error));
    EXPECT_EQ(file_text(tree.outside() / "target"), "do not touch\n");
}

TEST(RotatingFile, ADirectoryInThePlaceOfTheLogIsRefused) {
    const testing_support::TempTree tree;
    std::filesystem::create_directories(tree.site() / "audit.log");
    RotatingFile file(file_options(tree.site() / "audit.log", 1000, 2));
    std::string error;
    EXPECT_FALSE(file.open(&error));
}

TEST(RotatingFile, AWriteThatFailsIsNotTriedAgainBeforeTheRetryTimeAndThenIsDoneAfresh) {
    const testing_support::TempTree tree;
    const auto path = tree.site() / "audit.log";
    std::atomic<std::uint64_t> now{1000};
    RotatingFile file(file_options(path, 20, 1), [&now] { return now.load(); });
    ASSERT_TRUE(file.open(nullptr));
    ASSERT_TRUE(file.write("0123456789\n"));

    // The rotation cannot be done: a file cannot be renamed over a directory.
    const auto blocker = tree.site() / "audit.log.1";
    testing_support::TempTree::write(blocker, "inside", "x");
    EXPECT_FALSE(file.write("abcdefghij\n")) << "it needs the rotation, which cannot be done";

    std::filesystem::remove_all(blocker);
    now = 1500;
    EXPECT_FALSE(file.write("abcdefghij\n")) << "not again at once: a full disk would be asked "
                                                "a thousand times a second";
    EXPECT_EQ(file_text(path), "0123456789\n") << "and nothing was written in the meantime";

    now = 2000;
    EXPECT_TRUE(file.write("abcdefghij\n")) << "a second after the failure it is tried again";
    EXPECT_EQ(file_text(path.string() + ".1"), "0123456789\n");
    EXPECT_EQ(file_text(path), "abcdefghij\n");
}
