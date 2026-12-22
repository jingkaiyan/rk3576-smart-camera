#include "app_release_lease.hpp"
#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rkrobot
{
AppReleaseLease::AppReleaseLease(const std::filesystem::path& project)
{
    const auto state = project / ".app-release";
    if (::mkdir(state.c_str(), 0700) != 0 && errno != EEXIST)
    {
        throw std::runtime_error("Cannot create private release state directory");
    }

    struct stat info
    {
    };

    if (::lstat(state.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != ::geteuid()
        || (info.st_mode & 0777) != 0700)
    {
        throw std::runtime_error("Release state must be an owned private directory");
    }
    descriptor_ = ::open((state / "lock").c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    try
    {
        if (descriptor_ < 0 || ::fstat(descriptor_, &info) != 0 || !S_ISREG(info.st_mode)
            || info.st_uid != ::geteuid() || (info.st_mode & 0777) != 0600)
        {
            throw std::runtime_error("Release lock must be an owned private regular file");
        }
        if (::flock(descriptor_, LOCK_SH | LOCK_NB) != 0)
        {
            throw std::runtime_error("Application update is active; retry after it finishes");
        }
        if (::lstat((state / "pending.json").c_str(), &info) == 0 || errno != ENOENT)
        {
            throw std::runtime_error("Incomplete application update; run app_release.py recover");
        }
    }
    catch (...)
    {
        if (descriptor_ >= 0)
        {
            ::close(descriptor_);
            descriptor_ = -1;
        }
        throw;
    }
}

AppReleaseLease::~AppReleaseLease()
{
    if (descriptor_ >= 0)
    {
        ::close(descriptor_);
    }
}
} // namespace rkrobot
