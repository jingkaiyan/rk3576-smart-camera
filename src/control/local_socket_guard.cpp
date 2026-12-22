#include "local_socket_guard.hpp"

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace rkrobot
{
namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}
} // namespace

LocalSocketGuard::LocalSocketGuard(std::string value)
    : path(std::move(value))
{
    try
    {
        const std::filesystem::path target(path);
        require(target.is_absolute() && path.size() < sizeof(sockaddr_un::sun_path)
                    && target.filename() != "." && target.filename() != "..",
                "invalid socket path");

        struct stat parent
        {
        }, guard{};

        require(lstat(target.parent_path().c_str(), &parent) == 0 && S_ISDIR(parent.st_mode)
                    && parent.st_uid == getuid() && (parent.st_mode & 0077) == 0,
                "socket parent must be owned private directory (0700)");
        ownership_ = open((path + ".owner").c_str(),
                          O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK,
                          0600);
        require(ownership_ >= 0 && fstat(ownership_, &guard) == 0 && S_ISREG(guard.st_mode)
                    && guard.st_uid == getuid() && (guard.st_mode & 0777) == 0600
                    && guard.st_nlink == 1,
                "invalid socket ownership file");
        require(flock(ownership_, LOCK_EX | LOCK_NB) == 0, "socket namespace already owned");
        recover_stale_socket();
    }
    catch (...)
    {
        if (ownership_ >= 0)
        {
            close(ownership_);
        }
        throw;
    }
}

void LocalSocketGuard::recover_stale_socket()
{
    struct stat before
    {
    };

    if (lstat(path.c_str(), &before) != 0)
    {
        require(errno == ENOENT, "cannot inspect socket path");
        return;
    }
    require(S_ISSOCK(before.st_mode) && before.st_uid == getuid() && (before.st_mode & 0077) == 0,
            "existing socket path is not an owned private socket");
    const int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    require(probe >= 0, "create socket recovery probe");
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    const auto connected = connect(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    const auto failure = errno;
    close(probe);
    require(connected < 0 && failure == ECONNREFUSED, "socket still active or unavailable");

    struct stat current
    {
    };

    require(lstat(path.c_str(), &current) == 0 && current.st_dev == before.st_dev
                && current.st_ino == before.st_ino && S_ISSOCK(current.st_mode),
            "socket identity changed during recovery");
    require(unlink(path.c_str()) == 0, "remove confirmed stale socket");
}

void LocalSocketGuard::mark_bound()
{
    struct stat state
    {
    };

    require(lstat(path.c_str(), &state) == 0 && S_ISSOCK(state.st_mode) && state.st_uid == getuid(),
            "cannot identify bound socket");
    device = state.st_dev;
    inode = state.st_ino;
    bound = true;
}

LocalSocketGuard::~LocalSocketGuard()
{
    struct stat state
    {
    };

    if (bound && lstat(path.c_str(), &state) == 0 && state.st_dev == device && state.st_ino == inode
        && S_ISSOCK(state.st_mode) && state.st_uid == getuid())
    {
        unlink(path.c_str());
    }
    if (ownership_ >= 0)
    {
        close(ownership_);
    }
}
} // namespace rkrobot
