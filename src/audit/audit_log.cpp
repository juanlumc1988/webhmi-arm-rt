// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/audit/audit_log.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <exception>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include "webhmi/http/audit.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace audit {

namespace {

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

std::int64_t wall_ms() {
    return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::system_clock::now().time_since_epoch())
                                         .count());
}

constexpr std::uint64_t kRetryAfterFailureMs = 1000;

// A JSON string: what is not printable ASCII is written as an escape, so that nothing a client
// sent can end the line, quote the string or make the file anything but one record per line.
void append_string(std::string* out, std::string_view text) {
    static const char kHex[] = "0123456789abcdef";
    out->push_back('"');
    for (const char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') {
            out->push_back('\\');
            out->push_back(ch);
        } else if (c < 0x20 || c >= 0x7f) {
            out->append("\\u00");
            out->push_back(kHex[c >> 4]);
            out->push_back(kHex[c & 0x0f]);
        } else {
            out->push_back(ch);
        }
    }
    out->push_back('"');
}

std::string iso_time(std::int64_t ms) {
    const std::int64_t clamped = ms < 0 ? 0 : ms;
    const std::time_t seconds  = static_cast<std::time_t>(clamped / 1000);
    std::tm parts{};
    ::gmtime_r(&seconds, &parts);
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                  parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday, parts.tm_hour,
                  parts.tm_min, parts.tm_sec, static_cast<int>(clamped % 1000));
    return buffer;
}

std::string head(std::uint64_t seq, std::int64_t time_ms, const char* type) {
    return "{\"seq\":" + std::to_string(seq) + ",\"ts\":\"" + iso_time(time_ms) + "\",\"type\":\"" +
           type + "\"";
}

// What is recorded of a request when only the changes are.
bool is_change_or_refusal(const http::AuditEvent& e) {
    if (e.method != http::Method::kGet && e.method != http::Method::kHead) {
        return true;
    }
    switch (e.status) {
    case 401:
    case 403:
    case 413:
    case 414:
    case 415:
    case 429:
    case 431:
        return true;
    default:
        return false;
    }
}

}  // namespace

// ---- RotatingFile -------------------------------------------------------------------------

RotatingFile::RotatingFile(const Options& options, Clock clock)
    : options_(options), clock_(clock ? std::move(clock) : Clock(steady_ms)) {}

RotatingFile::~RotatingFile() {
    close_locked();
}

bool RotatingFile::open(std::string* error) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return open_locked(error);
}

std::uint64_t RotatingFile::rotations() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return rotations_;
}

bool RotatingFile::open_locked(std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        close_locked();
        return false;
    };
    // O_NOFOLLOW: a symbolic link in the place of the log is somebody's idea, not ours.
    fd_ = ::open(options_.path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW,
                 S_IRUSR | S_IWUSR);
    if (fd_ < 0) {
        return fail("cannot open the audit log " + options_.path + ": " + std::strerror(errno));
    }
    struct stat st {};
    if (::fstat(fd_, &st) != 0 || !S_ISREG(st.st_mode)) {
        return fail(options_.path + " is not a regular file");
    }
    size_   = static_cast<std::uint64_t>(st.st_size);
    failed_ = false;
    return true;
}

void RotatingFile::close_locked() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool RotatingFile::rotate_locked() {
    close_locked();
    const std::string base = options_.path;
    if (options_.keep == 0) {
        // Nothing is kept: the file that is full is the one that goes.
        if (::unlink(base.c_str()) != 0 && errno != ENOENT) {
            return false;
        }
        ++rotations_;
        return open_locked(nullptr);
    }
    const auto numbered = [&](std::uint32_t i) { return base + "." + std::to_string(i); };
    // The oldest goes, the others move up by one, and the current one becomes the first.
    ::unlink(numbered(options_.keep).c_str());
    for (std::uint32_t i = options_.keep; i-- > 1;) {
        if (::rename(numbered(i).c_str(), numbered(i + 1).c_str()) != 0 && errno != ENOENT) {
            return false;
        }
    }
    if (::rename(base.c_str(), numbered(1).c_str()) != 0 && errno != ENOENT) {
        return false;
    }
    ++rotations_;
    return open_locked(nullptr);
}

bool RotatingFile::write(std::string_view lines) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t now = clock_();
    const auto fail         = [&] {
        close_locked();
        failed_      = true;
        retry_at_ms_ = now + kRetryAfterFailureMs;
        return false;
    };
    if (fd_ < 0) {
        if (failed_ && now < retry_at_ms_) {
            return false;  // not again at once: a full disk would be asked a thousand times a
                           // second
        }
        if (!open_locked(nullptr)) {
            return fail();
        }
    }
    if (size_ > 0 && size_ + lines.size() > options_.max_bytes && !rotate_locked()) {
        return fail();
    }
    std::size_t done = 0;
    while (done < lines.size()) {
        const ssize_t n = ::write(fd_, lines.data() + done, lines.size() - done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return fail();
        }
        done += static_cast<std::size_t>(n);
    }
    size_ += lines.size();
    return true;
}

// ---- AuditLog -----------------------------------------------------------------------------

AuditLog::AuditLog(IAuditOutput* output, const AuditOptions& options, WallClock clock)
    : output_(output), options_(options), clock_(clock ? std::move(clock) : WallClock(wall_ms)) {}

AuditLog::~AuditLog() {
    stop();
}

bool AuditLog::start(std::string* error) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (thread_.joinable()) {
            return true;
        }
        stopping_ = false;
    }
    try {
        thread_ = std::thread([this] { run(); });
    } catch (const std::exception& e) {
        if (error != nullptr) {
            *error = std::string("cannot create the audit thread: ") + e.what();
        }
        return false;
    }
    return true;
}

void AuditLog::stop() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void AuditLog::record(const http::AuditEvent& event) {
    if (!options_.all_requests && !is_change_or_refusal(event)) {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++counters_.skipped;
        return;
    }
    Item item;
    item.kind    = Item::Kind::kRequest;
    item.request = event;
    enqueue(std::move(item));
}

void AuditLog::record_command(const CommandAudit& command) {
    Item item;
    item.kind    = Item::Kind::kCommand;
    item.command = command;
    enqueue(std::move(item));
}

void AuditLog::enqueue(Item item) {
    item.time_ms = clock_();
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || queue_.size() >= options_.queue_entries) {
            ++counters_.dropped;
            ++dropped_unreported_;
            return;
        }
        queue_.push_back(std::move(item));
        ++counters_.queued;
    }
    wake_.notify_one();
}

AuditCounters AuditLog::counters() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return counters_;
}

void AuditLog::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        wake_.wait(lock,
                   [this] { return stopping_ || !queue_.empty() || dropped_unreported_ > 0; });
        if (queue_.empty() && dropped_unreported_ == 0) {
            return;  // stopping, and nothing is left
        }
        std::deque<Item> batch;
        batch.swap(queue_);
        const std::uint64_t dropped = dropped_unreported_;
        dropped_unreported_         = 0;
        lock.unlock();

        // What is written is formatted and written without the mutex: a slow disk holds up this
        // thread and nobody else.
        std::string lines;
        std::uint64_t count = 0;
        for (const Item& item : batch) {
            lines += format(item, ++seq_);
            ++count;
        }
        if (dropped > 0) {
            lines += format_gap(dropped, clock_(), ++seq_);
            ++count;
        }
        const bool ok = output_ != nullptr && output_->write(lines);

        lock.lock();
        if (ok) {
            counters_.written += count;
            continue;
        }
        // Nothing of this batch is on disk, and neither is the line that would have said how many
        // events were dropped: all of it is owed to the next line that is written.
        counters_.write_failures += batch.size();
        dropped_unreported_ += batch.size() + dropped;
        if (stopping_) {
            return;  // it is not going to get better, and the caller is waiting for this thread
        }
        wake_.wait_for(lock, std::chrono::milliseconds(options_.retry_ms),
                       [this] { return stopping_; });
    }
}

std::string AuditLog::format(const Item& item, std::uint64_t seq) const {
    std::string line;
    if (item.kind == Item::Kind::kRequest) {
        const http::AuditEvent& e = item.request;
        line                      = head(seq, item.time_ms, "request");
        line += ",\"addr\":";
        append_string(&line, e.remote_address);
        line += ",\"method\":";
        append_string(&line, http::to_string(e.method));
        line += ",\"path\":";
        append_string(&line, e.path);
        line += ",\"status\":" + std::to_string(e.status);
        line += ",\"user\":";
        append_string(&line, e.user);
        line += ",\"us\":" + std::to_string(e.duration_us) + "}\n";
    } else {
        const CommandAudit& c = item.command;
        line                  = head(seq, item.time_ms, "command");
        line += ",\"user\":";
        append_string(&line, c.user);
        line += ",\"addr\":";
        append_string(&line, c.remote_address);
        line += ",\"id\":" + std::to_string(c.id) + ",\"cmd\":";
        append_string(&line, c.type);
        line += ",\"arg\":" + std::to_string(c.argument) + ",\"result\":";
        append_string(&line, c.result);
        line += "}\n";
    }
    return line;
}

std::string AuditLog::format_gap(std::uint64_t dropped, std::int64_t time_ms,
                                 std::uint64_t seq) const {
    return head(seq, time_ms, "gap") + ",\"dropped\":" + std::to_string(dropped) + "}\n";
}

}  // namespace audit
}  // namespace webhmi
