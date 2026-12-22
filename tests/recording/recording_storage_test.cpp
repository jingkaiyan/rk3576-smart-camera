#include "recording_storage.hpp"
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <fcntl.h>
#include <unistd.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace
{
namespace fs = std::filesystem;
using namespace rkrobot;

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

struct Temporary
{
    fs::path path;
    int fd{-1};

    Temporary()
    {
        char pattern[] = "/tmp/rk-recording-budget-XXXXXX";
        auto* created = ::mkdtemp(pattern);
        require(created != nullptr, "temporary storage unavailable");
        path = created;
        fd = ::open(path.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        require(fd >= 0, "temporary directory open failed");
    }

    ~Temporary()
    {
        ::close(fd);
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void sized(const fs::path& file, unsigned bytes)
{
    std::ofstream stream(file);
    stream << std::string(bytes, 'x');
    require(bool(stream), "fixture write failed");
}

void expect(RecordingStorageGuard& guard, RecordingStorageFailure reason)
{
    bool failed = false;
    try
    {
        guard.begin();
    }
    catch (const RecordingStorageError& error)
    {
        failed = error.reason() == reason;
    }
    require(failed, "storage failure reason mismatch");
}

void boundaries()
{
    RecordingStoragePolicy policy{100, 500, 50};
    require(RecordingStorageGuard::admission(policy, 400, 150) == RecordingStorageFailure::None,
            "exact reservation boundary rejected");
    require(RecordingStorageGuard::admission(policy, 401, 150) == RecordingStorageFailure::Quota,
            "directory overflow accepted");
    require(RecordingStorageGuard::admission(policy, 400, 149) == RecordingStorageFailure::Reserve,
            "free reserve overflow accepted");
    policy.reserve_bytes = UINT64_MAX;
    require(RecordingStorageGuard::admission(policy, 0, UINT64_MAX)
                == RecordingStorageFailure::Reserve,
            "reservation arithmetic overflowed");
}

void inventory_and_ownership()
{
    Temporary temporary;
    sized(temporary.path / "recording-old-1-1.mp4", 300);
    sized(temporary.path / "recording-old-2-1.mp4.partial", 50);
    sized(temporary.path / "foreign.bin", 4000);
    RecordingStoragePolicy policy{1000, 1350, 0};
    {
        RecordingStorageGuard owner(temporary.fd, policy);
        owner.begin();
        require(owner.snapshot().used_before == 350, "unindexed or partial bytes not counted");
        RecordingStorageGuard competing(temporary.fd, policy);
        expect(competing, RecordingStorageFailure::Busy);
    }
    {
        RecordingStorageGuard next(temporary.fd, policy);
        next.begin();
    }
    policy.directory_bytes = 1349;
    RecordingStorageGuard full(temporary.fd, policy);
    expect(full, RecordingStorageFailure::Quota);
    require(fs::file_size(temporary.path / "recording-old-1-1.mp4") == 300
                && fs::file_size(temporary.path / "recording-old-2-1.mp4.partial") == 50,
            "budget guard modified existing media");
    fs::create_symlink("foreign.bin", temporary.path / "recording-link-1-1.mp4");
    policy.directory_bytes = 10000;
    RecordingStorageGuard unsafe(temporary.fd, policy);
    expect(unsafe, RecordingStorageFailure::Unavailable);
}

void prewrite_and_reserve()
{
    Temporary temporary;
    const int file = ::openat(temporary.fd, "payload", O_RDWR | O_CREAT | O_EXCL, 0600);
    require(file >= 0, "write fixture unavailable");
    RecordingStorageGuard guard(temporary.fd, {16, 0, 0});
    guard.begin();
    require(guard.check_write(file, 8) == RecordingStorageFailure::None, "valid write rejected");
    require(::write(file, "12345678", 8) == 8, "fixture write failed");
    require(::lseek(file, 12, SEEK_SET) == 12, "fixture seek failed");
    require(guard.check_write(file, 4) == RecordingStorageFailure::None,
            "boundary seek write rejected");
    require(::write(file, "1234", 4) == 4, "boundary write failed");
    require(::lseek(file, 14, SEEK_SET) == 14, "fixture rewind failed");
    require(guard.check_write(file, 3) == RecordingStorageFailure::FileLimit,
            "over-limit buffer passed prewrite guard");
    require(guard.check_write(file, UINT64_MAX) == RecordingStorageFailure::FileLimit,
            "overflow buffer passed guard");

    struct stat status
    {
    };

    require(::fstat(file, &status) == 0 && status.st_size == 16, "file exceeded cap");
    ::close(file);
    require(guard.snapshot().checked_writes == 2 && guard.snapshot().allowed_end_bytes == 16,
            "write allowance accounting incorrect");

    struct statvfs space
    {
    };

    require(::fstatvfs(temporary.fd, &space) == 0, "space fixture failed");
    const auto free = std::uint64_t(space.f_bavail) * space.f_frsize;
    RecordingStorageGuard reserve(temporary.fd, {1024, 0, free + 1});
    expect(reserve, RecordingStorageFailure::Reserve);
}
} // namespace

int main()
{
    try
    {
        boundaries();
        inventory_and_ownership();
        prewrite_and_reserve();
        std::cout
            << "PASS: reservation boundaries, managed bytes, ownership, prewrite cap and seek\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
