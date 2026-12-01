// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/bridge/shm_region.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>  // NOLINT(modernize-deprecated-headers): CLOCK_MONOTONIC and clock_gettime are POSIX, not in <ctime>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/seqlock.h"
#include "webhmi/bridge/spsc_ring.h"
#include "webhmi/bridge/triple_buffer.h"

namespace webhmi {
namespace bridge {

namespace {

constexpr std::size_t kMaxNameChars = 48;

// MADV_POPULATE_WRITE: Linux 5.14. Older headers do not define it, and older
// kernels answer EINVAL, which prefault() takes as "do it by touching".
#ifdef MADV_POPULATE_WRITE
constexpr int kMadvPopulateWrite = MADV_POPULATE_WRITE;
#else
constexpr int kMadvPopulateWrite = 23;
#endif

// POSIX allows almost anything after the leading slash, and what is allowed
// differs between systems. Stay with a set that is the same everywhere and
// cannot be taken for a path.
bool name_is_valid(const char* name) {
    if (name == nullptr || name[0] != '/') {
        return false;
    }
    const std::size_t length = std::strlen(name);
    if (length < 2 || length > kMaxNameChars + 1) {
        return false;
    }
    for (std::size_t i = 1; i < length; ++i) {
        const char c  = name[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    // "." and ".." are names of directories, not of objects.
    return std::strcmp(name, "/.") != 0 && std::strcmp(name, "/..") != 0;
}

OpenResult failure(OpenStatus status, int error_number = 0,
                   HeaderStatus header_status = HeaderStatus::kOk) {
    OpenResult r;
    r.status        = status;
    r.error_number  = error_number;
    r.header_status = header_status;
    return r;
}

OpenResult system_failure() {
    return failure(OpenStatus::kSystemError, errno);
}

// Closes a descriptor without disturbing errno, which the caller is about to
// report.
void close_quietly(int fd) {
    const int saved = errno;
    ::close(fd);
    errno = saved;
}

void sleep_millisecond() {
    struct timespec ts;
    ts.tv_sec  = 0;
    ts.tv_nsec = 1000000L;
    ::nanosleep(&ts, nullptr);
}

std::uint64_t now_ms() {
    struct timespec ts;
    ::clock_gettime(CLOCK_MONOTONIC, &ts);  // NOLINT(misc-include-cleaner): defined by <time.h>,
                                            // which include-cleaner does not attribute
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000U +
           static_cast<std::uint64_t>(ts.tv_nsec) / 1000000U;
}

}  // namespace

const char* to_string(OpenStatus status) {
    switch (status) {
    case OpenStatus::kOk:
        return "ok";
    case OpenStatus::kBadName:
        return "bad region name";
    case OpenStatus::kBadParams:
        return "ring sizes not allowed by the contract";
    case OpenStatus::kAlreadyExists:
        return "region already exists";
    case OpenStatus::kNotFound:
        return "region not found";
    case OpenStatus::kNotReady:
        return "region exists but its creator has not finished";
    case OpenStatus::kInvalidRegion:
        return "region does not match the contract";
    case OpenStatus::kLayoutMismatch:
        return "existing region has a different layout than requested";
    case OpenStatus::kSystemError:
        return "system call failed";
    }
    return "unknown";
}

SharedRegion::SharedRegion() noexcept = default;

SharedRegion::~SharedRegion() {
    release();
}

SharedRegion::SharedRegion(SharedRegion&& other) noexcept
    : base_(other.base_), bytes_(other.bytes_), unlink_on_close_(other.unlink_on_close_),
      telemetry_(other.telemetry_), commands_(other.commands_), status_(other.status_),
      setpoints_(other.setpoints_) {
    std::memcpy(name_, other.name_, sizeof(name_));
    other.base_            = nullptr;
    other.bytes_           = 0;
    other.unlink_on_close_ = false;
}

SharedRegion& SharedRegion::operator=(SharedRegion&& other) noexcept {
    if (this != &other) {
        release();
        base_            = other.base_;
        bytes_           = other.bytes_;
        unlink_on_close_ = other.unlink_on_close_;
        std::memcpy(name_, other.name_, sizeof(name_));
        telemetry_             = other.telemetry_;
        commands_              = other.commands_;
        status_                = other.status_;
        setpoints_             = other.setpoints_;
        other.base_            = nullptr;
        other.bytes_           = 0;
        other.unlink_on_close_ = false;
    }
    return *this;
}

void SharedRegion::release() noexcept {
    if (base_ != nullptr) {
        ::munmap(base_, bytes_);
        if (unlink_on_close_) {
            ::shm_unlink(name_);
        }
    }
    base_            = nullptr;
    bytes_           = 0;
    unlink_on_close_ = false;
    telemetry_       = SpscRing<TelemetryEvent>();
    commands_        = SpscRing<Command>();
    status_          = Seqlock<Status>();
    setpoints_       = TripleBuffer<Setpoints>();
}

bool SharedRegion::open_channels() noexcept {
    const RegionHeader& h = header();
    auto* base            = static_cast<unsigned char*>(base_);
    const auto channel    = [&](Channel c) -> const ChannelDesc& {
        return h.channels[static_cast<std::size_t>(c)];
    };
    const ChannelDesc& t = channel(Channel::kTelemetry);
    const ChannelDesc& m = channel(Channel::kCommands);
    const ChannelDesc& s = channel(Channel::kStatus);
    const ChannelDesc& p = channel(Channel::kSetpoints);
    return SpscRing<TelemetryEvent>::attach(base + t.offset, t.bytes, t.slot_count, &telemetry_) &&
           SpscRing<Command>::attach(base + m.offset, m.bytes, m.slot_count, &commands_) &&
           Seqlock<Status>::attach(base + s.offset, s.bytes, &status_) &&
           TripleBuffer<Setpoints>::attach(base + p.offset, p.bytes, &setpoints_);
}

void SharedRegion::prefault(PrefaultMethod method) noexcept {
    if (base_ == nullptr) {
        return;
    }
    if (method == PrefaultMethod::kAuto && ::madvise(base_, bytes_, kMadvPopulateWrite) == 0) {
        return;
    }
    const long page_size = ::sysconf(_SC_PAGESIZE);
    const auto stride    = static_cast<std::size_t>(page_size > 0 ? page_size : 4096);
    auto* bytes          = static_cast<unsigned char*>(base_);
    for (std::size_t offset = 0; offset < bytes_; offset += stride) {
        // A write the CPU must perform to a page-aligned word, that changes
        // nothing: it stores the value it has just read, and if another process
        // changed the word in between, the exchange fails and stores nothing.
        auto* word         = reinterpret_cast<std::atomic<std::uint32_t>*>(bytes + offset);
        std::uint32_t seen = word->load(std::memory_order_relaxed);
        word->compare_exchange_strong(seen, seen, std::memory_order_relaxed);
    }
}

bool SharedRegion::valid_name(const char* name) {
    return name_is_valid(name);
}

bool SharedRegion::unlink(const char* name) {
    if (!name_is_valid(name)) {
        errno = EINVAL;
        return false;
    }
    return ::shm_unlink(name) == 0;
}

OpenResult SharedRegion::attach_once(const char* name, SharedRegion* out) {
    const int fd = ::shm_open(name, O_RDWR | O_CLOEXEC, 0);
    if (fd < 0) {
        return errno == ENOENT ? failure(OpenStatus::kNotFound) : system_failure();
    }
    struct stat st;
    if (::fstat(fd, &st) != 0) {
        const OpenResult r = system_failure();
        close_quietly(fd);
        return r;
    }
    // The creator sizes the object before it maps and fills it, so a file that
    // is still too small is a creator that has not got that far.
    const auto size = static_cast<std::uint64_t>(st.st_size);
    if (size < sizeof(RegionHeader)) {
        close_quietly(fd);
        return failure(OpenStatus::kNotReady);
    }
    // Offsets in the header are 32-bit; anything larger cannot be a region.
    if (size > std::numeric_limits<std::uint32_t>::max()) {
        close_quietly(fd);
        return failure(OpenStatus::kInvalidRegion, 0, HeaderStatus::kBadHeader);
    }
    void* base =
        ::mmap(nullptr, static_cast<std::size_t>(size), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        const OpenResult r = system_failure();
        close_quietly(fd);
        return r;
    }
    ::close(fd);

    const auto* header         = static_cast<const RegionHeader*>(base);
    const HeaderStatus verdict = validate_header(*header, static_cast<std::size_t>(size));
    if (verdict != HeaderStatus::kOk) {
        // A magic that is still zero is a creator that is still initialising, and the caller
        // is to try again; anything else that fails is not a region of ours. The verdict says
        // which from one read of the magic: reading it again here to find out is how a creator
        // that publishes in between made a region that was not ready fail for good.
        ::munmap(base, static_cast<std::size_t>(size));
        return verdict == HeaderStatus::kNotPublished
                   ? failure(OpenStatus::kNotReady)
                   : failure(OpenStatus::kInvalidRegion, 0, verdict);
    }

    SharedRegion region;
    region.base_            = base;
    region.bytes_           = static_cast<std::size_t>(size);
    region.unlink_on_close_ = false;
    std::strncpy(region.name_, name, sizeof(region.name_) - 1);
    if (!region.open_channels()) {
        // release() unmaps; it must not unlink what this call did not create.
        return failure(OpenStatus::kInvalidRegion, 0, HeaderStatus::kBadChannel);
    }
    *out = std::move(region);
    return failure(OpenStatus::kOk);
}

OpenResult SharedRegion::attach(const char* name, SharedRegion* out, std::uint32_t wait_ms) {
    if (!name_is_valid(name)) {
        return failure(OpenStatus::kBadName);
    }
    if (out == nullptr) {
        return failure(OpenStatus::kBadParams);
    }
    const std::uint64_t deadline = now_ms() + wait_ms;
    for (;;) {
        const OpenResult r = attach_once(name, out);
        const bool retry   = r.status == OpenStatus::kNotFound || r.status == OpenStatus::kNotReady;
        if (!retry || now_ms() >= deadline) {
            return r;
        }
        sleep_millisecond();
    }
}

OpenResult SharedRegion::create(const char* name, const CreateOptions& options, SharedRegion* out) {
    if (!name_is_valid(name)) {
        return failure(OpenStatus::kBadName);
    }
    if (out == nullptr) {
        return failure(OpenStatus::kBadParams);
    }

    RegionHeader scratch;
    std::size_t total = 0;
    if (compute_layout(options.layout, &scratch, &total) != LayoutStatus::kOk) {
        return failure(OpenStatus::kBadParams);
    }

    const int fd = ::shm_open(name, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (errno != EEXIST) {
            return system_failure();
        }
        if (options.on_existing == ExistingPolicy::kFail) {
            return failure(OpenStatus::kAlreadyExists);
        }
        // Adopt: it must already be a good region, and exactly the shape asked for.
        SharedRegion existing;
        const OpenResult r = attach_once(name, &existing);
        if (!r.ok()) {
            return r;
        }
        const RegionHeader& h = existing.header();
        bool same             = h.region_bytes == total;
        for (std::size_t i = 0; same && i < kChannelCount; ++i) {
            same = h.channels[i].offset == scratch.channels[i].offset &&
                   h.channels[i].bytes == scratch.channels[i].bytes &&
                   h.channels[i].slot_size == scratch.channels[i].slot_size &&
                   h.channels[i].slot_count == scratch.channels[i].slot_count;
        }
        if (!same) {
            return failure(OpenStatus::kLayoutMismatch);
        }
        existing.unlink_on_close_ = options.unlink_on_close;
        *out                      = std::move(existing);
        return failure(OpenStatus::kOk);
    }

    // From here on, anything that goes wrong must remove the name again: a
    // half-built region left in /dev/shm would be an attach() that never succeeds.
    const auto fail = [&](OpenResult result) {
        const int saved = errno;
        ::close(fd);
        ::shm_unlink(name);
        errno = saved;
        return result;
    };
    // shm_open applies the umask; fchmod does not, so the mode is what was asked.
    if (::fchmod(fd, static_cast<mode_t>(options.mode)) != 0) {
        return fail(system_failure());
    }
    if (options.group_id != -1 &&
        ::fchown(fd, static_cast<uid_t>(-1), static_cast<gid_t>(options.group_id)) != 0) {
        return fail(system_failure());
    }
    if (::ftruncate(fd, static_cast<off_t>(total)) != 0) {
        return fail(system_failure());
    }
    void* base = ::mmap(nullptr, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        return fail(system_failure());
    }
    ::close(fd);

    // The object was just sized, so it reads as zeros; the header is written
    // and every channel laid out before the magic makes any of it visible.
    auto* header = new (base) RegionHeader;
    compute_layout(options.layout, header, &total);
    auto* bytes   = static_cast<unsigned char*>(base);
    const auto at = [&](Channel c) { return header->channels[static_cast<std::size_t>(c)]; };
    SpscRing<TelemetryEvent> telemetry;
    SpscRing<Command> commands;
    Seqlock<Status> status;
    TripleBuffer<Setpoints> setpoints;
    const ChannelDesc t = at(Channel::kTelemetry);
    const ChannelDesc m = at(Channel::kCommands);
    const ChannelDesc s = at(Channel::kStatus);
    const ChannelDesc p = at(Channel::kSetpoints);
    const bool laid_out =
        SpscRing<TelemetryEvent>::create(bytes + t.offset, t.bytes, t.slot_count, &telemetry) &&
        SpscRing<Command>::create(bytes + m.offset, m.bytes, m.slot_count, &commands) &&
        Seqlock<Status>::create(bytes + s.offset, s.bytes, &status) &&
        TripleBuffer<Setpoints>::create(bytes + p.offset, p.bytes, &setpoints);
    if (!laid_out) {
        ::munmap(base, total);
        ::shm_unlink(name);
        return failure(OpenStatus::kBadParams);
    }
    header->magic.store(kMagic, std::memory_order_release);

    SharedRegion region;
    region.base_            = base;
    region.bytes_           = total;
    region.unlink_on_close_ = options.unlink_on_close;
    std::strncpy(region.name_, name, sizeof(region.name_) - 1);
    region.telemetry_ = telemetry;
    region.commands_  = commands;
    region.status_    = status;
    region.setpoints_ = setpoints;
    *out              = std::move(region);
    return failure(OpenStatus::kOk);
}

}  // namespace bridge
}  // namespace webhmi
