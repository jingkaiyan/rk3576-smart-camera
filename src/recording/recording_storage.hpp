#pragma once
#include <atomic>
#include <cstdint>
#include <stdexcept>

namespace rkrobot
{
struct RecordingStoragePolicy
{
    std::uint64_t file_bytes{64u * 1024 * 1024};
    std::uint64_t directory_bytes{0}; // Zero disables managed-directory admission.
    std::uint64_t reserve_bytes{0};   // Zero preserves legacy no-reserve admission.
};

enum class RecordingStorageFailure
{
    None,
    Quota,
    FileLimit,
    Reserve,
    Unavailable,
    Busy,
    Io
};
std::uint64_t recording_managed_bytes(int directory);
const char* recording_storage_reason(RecordingStorageFailure failure);
void validate_recording_storage(const RecordingStoragePolicy& policy);

class RecordingStorageError : public std::runtime_error
{
  public:
    explicit RecordingStorageError(RecordingStorageFailure reason);

    RecordingStorageFailure reason() const
    {
        return reason_;
    }

  private:
    RecordingStorageFailure reason_;
};

struct RecordingStorageSnapshot
{
    std::uint64_t used_before{}, available_before{}, checked_writes{}, allowed_end_bytes{};
    RecordingStorageFailure failure{RecordingStorageFailure::None};
};

// The directory FD is borrowed from the recorder. begin runs before capture/file
// creation; check_write runs on the serialized file sink streaming thread.
class RecordingStorageGuard
{
  public:
    RecordingStorageGuard(int directory, RecordingStoragePolicy policy) noexcept;
    ~RecordingStorageGuard();
    RecordingStorageGuard(const RecordingStorageGuard&) = delete;
    RecordingStorageGuard& operator=(const RecordingStorageGuard&) = delete;
    void begin();
    RecordingStorageFailure check_write(int file, std::uint64_t bytes) noexcept;
    RecordingStorageFailure schedule_writeback(int file) noexcept;
    RecordingStorageSnapshot snapshot() const noexcept;
    static RecordingStorageFailure
    admission(const RecordingStoragePolicy& policy, std::uint64_t used, std::uint64_t available);

  private:
    int directory_, lease_{-1};
    RecordingStoragePolicy policy_;
    std::uint64_t used_before_{}, available_before_{};
    std::int64_t writeback_offset_{};
    std::atomic<std::uint64_t> writes_{0}, allowed_end_{0};
    std::atomic<RecordingStorageFailure> failure_{RecordingStorageFailure::None};
    RecordingStorageFailure deny(RecordingStorageFailure failure) noexcept;
};
} // namespace rkrobot
