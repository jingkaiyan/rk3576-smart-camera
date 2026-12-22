#include "app_release_lease.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>

void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

int main()
{
    char pattern[] = "/tmp/rk-release-XXXXXX";
    const auto* path = ::mkdtemp(pattern);
    if (!path)
    {
        return 1;
    }
    const std::filesystem::path root(path);
    try
    {
        const auto lock = root / ".app-release/lock";
        {
            rkrobot::AppReleaseLease application(root);
            const int fd = ::open(lock.c_str(), O_RDWR | O_CLOEXEC);
            require(fd >= 0, "Lock not created");
            require(::flock(fd, LOCK_EX | LOCK_NB) != 0, "Updater entered a live application");
            ::close(fd);
        }
        const int fd = ::open(lock.c_str(), O_RDWR | O_CLOEXEC);
        require(fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0, "Application lease leaked");
        bool rejected = false;
        try
        {
            rkrobot::AppReleaseLease application(root);
        }
        catch (const std::exception&)
        {
            rejected = true;
        }
        ::close(fd);
        require(rejected, "UI entered an active update");
        std::ofstream(root / ".app-release/pending.json") << "{}";
        rejected = false;
        try
        {
            rkrobot::AppReleaseLease application(root);
        }
        catch (const std::exception&)
        {
            rejected = true;
        }
        require(rejected, "UI entered an incomplete update");
        std::filesystem::remove(root / ".app-release/pending.json");
        std::filesystem::create_symlink("/etc/passwd", root / ".app-release/pending.json");
        rejected = false;
        try
        {
            rkrobot::AppReleaseLease application(root);
        }
        catch (const std::exception&)
        {
            rejected = true;
        }
        require(rejected, "Pending symlink was ignored");
        std::filesystem::remove_all(root);
        std::cout << "Release lifetime lock and incomplete-update guard passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::filesystem::remove_all(root);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
