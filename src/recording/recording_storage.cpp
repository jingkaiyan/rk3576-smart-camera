#include "recording_storage.hpp"
#include "recording_artifact_name.hpp"
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <limits>
#include <string>

namespace rkrobot
{
namespace
{
bool available_space(int file, std::uint64_t& bytes) noexcept
{
    struct statvfs status
    {
    };

    if (::fstatvfs(file, &status) != 0 || !status.f_frsize
        || status.f_bavail > UINT64_MAX / status.f_frsize)
    {
        return false;
    }
    bytes = std::uint64_t(status.f_bavail) * status.f_frsize;
    return true;
}

std::uint64_t managed_bytes(int directory)
{
    const int fd = ::openat(directory, ".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        throw RecordingStorageError(RecordingStorageFailure::Unavailable);
    }
    DIR* scan = ::fdopendir(fd);
    if (!scan)
    {
        ::close(fd);
        throw RecordingStorageError(RecordingStorageFailure::Unavailable);
    }
    std::uint64_t total = 0;
    unsigned count = 0;
    try
    {
        for (;;)
        {
            errno = 0;
            auto* entry = ::readdir(scan);
            if (!entry)
            {
                if (errno)
                {
                    throw RecordingStorageError(RecordingStorageFailure::Unavailable);
                }
                break;
            }
            const std::string name = entry->d_name;
            if (name == "." || name == "..")
            {
                continue;
            }
            if (++count > 4096)
            {
                throw RecordingStorageError(RecordingStorageFailure::Unavailable);
            }
            if (!is_recording_artifact(name) && !is_recording_partial(name)
                && !is_recording_delete_marker(name))
            {
                continue;
            }

            struct stat status
            {
            };

            if (::fstatat(directory, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0
                || !S_ISREG(status.st_mode) || status.st_uid != ::geteuid() || status.st_size < 0)
            {
                throw RecordingStorageError(RecordingStorageFailure::Unavailable);
            }
            const auto size = std::uint64_t(status.st_size);
            if (size > UINT64_MAX - total)
            {
                throw RecordingStorageError(RecordingStorageFailure::Quota);
            }
            total += size;
        }
    }
    catch (...)
    {
        ::closedir(scan);
        throw;
    }
    ::closedir(scan);
    return total;
}
} // namespace

std::uint64_t recording_managed_bytes(int directory)
{
    return managed_bytes(directory);
}

const char* recording_storage_reason(RecordingStorageFailure failure)
{
    switch (failure)
    {
    case RecordingStorageFailure::None:
        return "";
    case RecordingStorageFailure::FileLimit:
        return "storage_file_limit";
    case RecordingStorageFailure::Quota:
        return "storage_quota";
    case RecordingStorageFailure::Reserve:
        return "storage_reserve";
    case RecordingStorageFailure::Busy:
        return "storage_busy";
    case RecordingStorageFailure::Io:
        return "storage_io";
    default:
        return "storage_unavailable";
    }
}

RecordingStorageError::RecordingStorageError(RecordingStorageFailure reason)
    : std::runtime_error(recording_storage_reason(reason)),
      reason_(reason)
{
}

void validate_recording_storage(const RecordingStoragePolicy& policy)
{
    if (!policy.file_bytes || policy.file_bytes > 4ull * 1024 * 1024 * 1024
        || (policy.directory_bytes && policy.directory_bytes < policy.file_bytes))
    {
        throw std::invalid_argument("Invalid recording storage policy");
    }
}

RecordingStorageGuard::RecordingStorageGuard(int directory, RecordingStoragePolicy policy) noexcept
    : directory_(directory),
      policy_(policy)
{
}

RecordingStorageGuard::~RecordingStorageGuard()
{
    if (lease_ >= 0)
    {
        ::close(lease_);
    }
}

RecordingStorageFailure RecordingStorageGuard::deny(RecordingStorageFailure failure) noexcept
{
    auto expected = RecordingStorageFailure::None;
    failure_.compare_exchange_strong(expected, failure);
    return failure_.load();
}

RecordingStorageFailure RecordingStorageGuard::admission(const RecordingStoragePolicy& policy,
                                                         std::uint64_t used,
                                                         std::uint64_t available)
{
    if (policy.directory_bytes
        && (used > policy.directory_bytes || policy.directory_bytes - used < policy.file_bytes))
    {
        return RecordingStorageFailure::Quota;
    }
    if (policy.reserve_bytes
        && (available < policy.reserve_bytes
            || available - policy.reserve_bytes < policy.file_bytes))
    {
        return RecordingStorageFailure::Reserve;
    }
    return RecordingStorageFailure::None;
}

void RecordingStorageGuard::begin()
{
    validate_recording_storage(policy_);
    try
    {
        if (policy_.directory_bytes || policy_.reserve_bytes)
        {
            lease_ = ::openat(directory_,
                              ".recording-writer.lock",
                              O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC,
                              0600);

            struct stat status
            {
            };

            if (lease_ < 0 || ::fstat(lease_, &status) != 0 || !S_ISREG(status.st_mode)
                || status.st_uid != ::geteuid() || status.st_nlink != 1 || (status.st_mode & 077))
            {
                throw RecordingStorageError(RecordingStorageFailure::Unavailable);
            }
            if (::flock(lease_, LOCK_EX | LOCK_NB) != 0)
            {
                throw RecordingStorageError(RecordingStorageFailure::Busy);
            }
        }
        if (policy_.directory_bytes)
        {
            used_before_ = managed_bytes(directory_);
        }
        if (policy_.reserve_bytes && !available_space(directory_, available_before_))
        {
            throw RecordingStorageError(RecordingStorageFailure::Io);
        }
        const auto failure = admission(policy_, used_before_, available_before_);
        if (failure != RecordingStorageFailure::None)
        {
            throw RecordingStorageError(failure);
        }
    }
    catch (const RecordingStorageError& error)
    {
        deny(error.reason());
        if (lease_ >= 0)
        {
            ::close(lease_);
            lease_ = -1;
        }
        throw;
    }
}

RecordingStorageFailure RecordingStorageGuard::check_write(int file, std::uint64_t bytes) noexcept
{
    if (failure_.load() != RecordingStorageFailure::None)
    {
        return failure_.load();
    }
    const auto offset = ::lseek(file, 0, SEEK_CUR);
    if (offset < 0)
    {
        return deny(RecordingStorageFailure::Io);
    }
    const auto position = std::uint64_t(offset);
    if (position > policy_.file_bytes || bytes > policy_.file_bytes - position)
    {
        return deny(RecordingStorageFailure::FileLimit);
    }
    if (policy_.reserve_bytes)
    {
        std::uint64_t available = 0;
        if (!available_space(file, available))
        {
            return deny(RecordingStorageFailure::Io);
        }
        if (available < policy_.reserve_bytes || bytes > available - policy_.reserve_bytes)
        {
            return deny(RecordingStorageFailure::Reserve);
        }
    }
    ++writes_;
    const auto end = position + bytes;
    auto maximum = allowed_end_.load();
    while (end > maximum && !allowed_end_.compare_exchange_weak(maximum, end))
    {
    }
    return RecordingStorageFailure::None;
}

RecordingStorageFailure RecordingStorageGuard::schedule_writeback(int file) noexcept
{
    // The sink pad is called before the incoming bytes are written.
    // Only submit ranges already written by the sink.
    constexpr off_t chunk = 1024 * 1024;
    const auto position = ::lseek(file, 0, SEEK_CUR);
    if (position < 0)
        return deny(RecordingStorageFailure::Io);
    const auto complete = position - position % chunk;
    if (complete <= writeback_offset_)
        return RecordingStorageFailure::None;
    if (::sync_file_range(file, writeback_offset_, complete - writeback_offset_,
                          SYNC_FILE_RANGE_WRITE) < 0
        && errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
        return deny(RecordingStorageFailure::Io);
    // fsync at publication remains the durability boundary.
    writeback_offset_ = complete;
    return RecordingStorageFailure::None;
}

RecordingStorageSnapshot RecordingStorageGuard::snapshot() const noexcept
{
    return {used_before_, available_before_, writes_.load(), allowed_end_.load(), failure_.load()};
}
} // namespace rkrobot
