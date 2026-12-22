#include "recording_export.hpp"
#include "recording_artifact_name.hpp"
#include <glib.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <linux/fs.h>
#include <fcntl.h>
#include <unistd.h>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <algorithm>

namespace rkrobot
{
namespace
{
namespace fs = std::filesystem;

class Failure : public std::runtime_error
{
  public:
    explicit Failure(const char* reason)
        : std::runtime_error(reason)
    {
    }
};

void require(bool value, const char* reason)
{
    if (!value)
    {
        throw Failure(reason);
    }
}

struct Directory
{
    int fd{-1};
    fs::path path;

    explicit Directory(const std::string& target)
    {
        require(fs::path(target).is_absolute(), "directory_invalid");
        std::error_code error;
        fs::create_directories(target, error);
        require(!error, "directory_unavailable");
        fd = ::open(target.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        require(fd >= 0, "directory_unavailable");
        try
        {
            path = fs::canonical(target);
            check();
        }
        catch (...)
        {
            ::close(fd);
            fd = -1;
            throw;
        }
    }

    ~Directory()
    {
        if (fd >= 0)
        {
            ::close(fd);
        }
    }

    void check() const
    {
        struct stat held
        {
        }, named{};

        require(::fstat(fd, &held) == 0 && ::lstat(path.c_str(), &named) == 0
                    && S_ISDIR(named.st_mode) && held.st_dev == named.st_dev
                    && held.st_ino == named.st_ino,
                "directory_changed");
    }

    bool room(std::uint64_t bytes, std::uint64_t reserve) const
    {
        struct statvfs status
        {
        };

        require(::fstatvfs(fd, &status) == 0 && status.f_frsize > 0, "space_query_failed");
        require(status.f_bavail <= UINT64_MAX / status.f_frsize, "space_query_failed");
        const auto available = std::uint64_t(status.f_bavail) * status.f_frsize;
        return bytes <= available && reserve <= available - bytes;
    }
};

struct Digest
{
    GChecksum* value{g_checksum_new(G_CHECKSUM_SHA256)};

    Digest()
    {
        require(value != nullptr, "hash_unavailable");
    }

    ~Digest()
    {
        g_checksum_free(value);
    }

    void update(const void* data, std::size_t size)
    {
        g_checksum_update(value, static_cast<const guchar*>(data), size);
    }

    std::string text() const
    {
        return g_checksum_get_string(value);
    }
};

struct Output
{
    Directory& directory;
    int fd{-1};

    struct stat identity
    {
    };

    std::string name;
    bool anonymous{false}, published{false};

    Output(Directory& directory, bool prefer_anonymous)
        : directory(directory)
    {
        if (prefer_anonymous)
        {
            fd = ::openat(directory.fd, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
            if (fd >= 0)
            {
                anonymous = true;
            }
            else if (errno != EOPNOTSUPP && errno != EINVAL && errno != EISDIR && errno != ENOSYS)
            {
                throw Failure("temporary_unavailable");
            }
        }
        if (fd < 0)
        {
            static std::atomic<std::uint64_t> sequence{0};
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            for (unsigned attempt = 0; attempt < 8; ++attempt)
            {
                name = ".export-" + std::to_string(::getpid()) + "-" + std::to_string(++sequence)
                       + "-" + std::to_string(stamp) + ".partial";
                fd = ::openat(directory.fd,
                              name.c_str(),
                              O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                              0600);
                if (fd >= 0 || errno != EEXIST)
                {
                    break;
                }
            }
        }
        require(fd >= 0, "temporary_unavailable");
        if (::fstat(fd, &identity) != 0 || !S_ISREG(identity.st_mode))
        {
            ::close(fd);
            fd = -1;
            throw Failure("temporary_unsafe");
        }
    }

    ~Output()
    {
        cleanup();
        if (fd >= 0)
        {
            ::close(fd);
        }
    }

    bool same_name() const
    {
        if (anonymous)
        {
            return true;
        }

        struct stat named
        {
        };

        return ::fstatat(directory.fd, name.c_str(), &named, AT_SYMLINK_NOFOLLOW) == 0
               && S_ISREG(named.st_mode) && named.st_dev == identity.st_dev
               && named.st_ino == identity.st_ino && named.st_nlink == 1;
    }

    bool cleanup() noexcept
    {
        if (anonymous || published || name.empty())
        {
            return true;
        }

        struct stat named
        {
        };

        if (::fstatat(directory.fd, name.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0)
        {
            return errno == ENOENT;
        }
        if (!same_name())
        {
            return false;
        }
        return ::unlinkat(directory.fd, name.c_str(), 0) == 0 && ::fsync(directory.fd) == 0;
    }

    void publish(const std::string& artifact)
    {
        require(same_name(), "temporary_identity_changed");
        int result;
        if (anonymous)
        {
            const auto source = "/proc/self/fd/" + std::to_string(fd);
            result = ::linkat(
                AT_FDCWD, source.c_str(), directory.fd, artifact.c_str(), AT_SYMLINK_FOLLOW);
        }
        else
        {
            result = ::syscall(SYS_renameat2,
                               directory.fd,
                               name.c_str(),
                               directory.fd,
                               artifact.c_str(),
                               RENAME_NOREPLACE);
        }
        require(result == 0, errno == EEXIST ? "target_exists" : "publish_failed");
        published = true;

        struct stat published_status
        {
        };

        require(
            ::fstatat(directory.fd, artifact.c_str(), &published_status, AT_SYMLINK_NOFOLLOW) == 0
                && S_ISREG(published_status.st_mode) && published_status.st_dev == identity.st_dev
                && published_status.st_ino == identity.st_ino,
            "published_identity_changed");
    }
};
} // namespace

struct RecordingExporter::Impl
{
    RecordingExportPolicy policy;
    Hook hook;
    mutable std::mutex mutex;
    RecordingExportSnapshot state;
    std::atomic<bool> cancelled{false};
    std::thread worker;

    Impl(RecordingExportPolicy policy, Hook hook)
        : policy(policy),
          hook(std::move(hook))
    {
    }

    void check_cancel() const
    {
        require(!cancelled.load(), "cancelled");
    }

    void update(const RecordingExportSnapshot& current)
    {
        std::lock_guard<std::mutex> lock(mutex);
        state = current;
    }

    void checkpoint(RecordingExportStep step, const Output& output)
    {
        if (hook)
        {
            hook(step, output.fd, output.name);
        }
    }

    void copy(const RecordingFile& source,
              Directory& directory,
              Output& output,
              RecordingExportSnapshot& result)
    {
        std::array<unsigned char, 65536> buffer;
        Digest source_hash;
        while (result.copied < result.size)
        {
            check_cancel();
            const auto wanted = std::min<std::uint64_t>(buffer.size(), result.size - result.copied);
            require(directory.room(wanted, policy.reserve_bytes), "space_insufficient");
            const auto count = ::pread(source.descriptor(), buffer.data(), wanted, result.copied);
            if (count < 0 && errno == EINTR)
            {
                continue;
            }
            require(count > 0, "source_read_failed");
            std::size_t written = 0;
            while (written < std::size_t(count))
            {
                check_cancel();
                const auto bytes = ::write(output.fd, buffer.data() + written, count - written);
                if (bytes < 0 && errno == EINTR)
                {
                    continue;
                }
                require(bytes > 0, errno == ENOSPC ? "space_insufficient" : "target_write_failed");
                written += bytes;
            }
            source_hash.update(buffer.data(), count);
            result.copied += count;
            update(result);
            checkpoint(RecordingExportStep::ChunkCopied, output);
        }
        require(source.unchanged(), "source_changed");
        require(::fsync(output.fd) == 0, "file_sync_failed");
        result.sha256 = source_hash.text();
        result.phase = "Verifying";
        update(result);
        checkpoint(RecordingExportStep::BeforeVerify, output);
        Digest target_hash;
        while (result.verified < result.size)
        {
            check_cancel();
            const auto wanted =
                std::min<std::uint64_t>(buffer.size(), result.size - result.verified);
            const auto count = ::pread(output.fd, buffer.data(), wanted, result.verified);
            if (count < 0 && errno == EINTR)
            {
                continue;
            }
            require(count > 0, "verification_read_failed");
            target_hash.update(buffer.data(), count);
            result.verified += count;
            update(result);
        }

        struct stat actual
        {
        };

        require(::fstat(output.fd, &actual) == 0 && actual.st_size >= 0
                    && std::uint64_t(actual.st_size) == result.size,
                "target_size_changed");
        require(target_hash.text() == result.sha256, "hash_mismatch");
    }

    RecordingExportSnapshot perform(const RecordingFile& source, RecordingExportSnapshot result)
    {
        Directory directory(result.directory);
        result.directory = directory.path.string();
        result.target = (directory.path / result.artifact).string();

        struct stat input
        {
        }, existing{};

        require(source.unchanged() && ::fstat(source.descriptor(), &input) == 0
                    && input.st_size > 0,
                "source_changed");
        result.size = input.st_size;
        require(result.size <= policy.max_bytes, "source_too_large");
        if (::fstatat(directory.fd, result.artifact.c_str(), &existing, AT_SYMLINK_NOFOLLOW) == 0)
        {
            throw Failure("target_exists");
        }
        require(errno == ENOENT, "target_unavailable");
        require(directory.room(result.size, policy.reserve_bytes), "space_insufficient");
        check_cancel();
        Output output(directory, policy.prefer_anonymous);
        result.staging = output.anonymous ? "anonymous" : "named";
        result.partial = output.name;
        try
        {
            copy(source, directory, output, result);
            checkpoint(RecordingExportStep::BeforePublish, output);
            check_cancel();
            require(source.unchanged(), "source_changed");
            directory.check();
            result.phase = "Publishing";
            update(result);
            output.publish(result.artifact);
            result.published = true;
            checkpoint(RecordingExportStep::Published, output);
            // After publication cancellation cannot remove a complete user file.
            require(::fsync(directory.fd) == 0, "directory_sync_failed");
            directory.check();
            result.phase = "Completed";
        }
        catch (const std::exception& error)
        {
            result.reason = error.what();
            result.published = output.published;
            result.phase = output.published               ? "Uncertain"
                           : result.reason == "cancelled" ? "Cancelled"
                                                          : "Failed";
            result.partial_retained = !output.cleanup();
        }
        return result;
    }

    void run(std::shared_ptr<RecordingFile> source, RecordingExportSnapshot result)
    {
        try
        {
            result = perform(*source, result);
        }
        catch (const std::exception& error)
        {
            result.reason = error.what();
            result.phase = result.reason == "cancelled" ? "Cancelled" : "Failed";
        }
        source.reset(); // Release the shared read lease before reporting completion.
        result.active = false;
        update(result);
    }
};

RecordingExporter::RecordingExporter(RecordingExportPolicy policy, Hook hook)
    : impl_(std::make_unique<Impl>(policy, std::move(hook)))
{
}

RecordingExporter::~RecordingExporter()
{
    cancel();
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
}

bool RecordingExporter::start(std::shared_ptr<RecordingFile> source, std::string directory)
{
    if (!source || !is_recording_artifact(source->artifact()))
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->state.active)
        {
            return false;
        }
    }
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
    RecordingExportSnapshot initial;
    initial.phase = "Copying";
    initial.active = true;
    initial.artifact = source->artifact();
    initial.directory = std::move(directory);
    impl_->cancelled = false;
    impl_->update(initial);
    try
    {
        impl_->worker = std::thread(
            [this, file = std::move(source), initial]() mutable
            {
                impl_->run(std::move(file), initial);
            });
    }
    catch (const std::exception&)
    {
        initial.active = false;
        initial.phase = "Failed";
        initial.reason = "worker_unavailable";
        impl_->update(initial);
        return false;
    }
    return true;
}

void RecordingExporter::cancel()
{
    impl_->cancelled = true;
}

RecordingExportSnapshot RecordingExporter::snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->state;
}
} // namespace rkrobot
