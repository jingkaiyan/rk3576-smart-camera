#include "local_socket_guard.hpp"
#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace
{
int bind_socket(const std::string& path, bool listening)
{
    const int descriptor = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(descriptor >= 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    assert(path.size() < sizeof(address.sun_path));
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    assert(bind(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    assert(chmod(path.c_str(), 0600) == 0);
    if (listening)
    {
        assert(listen(descriptor, 8) == 0);
    }
    return descriptor;
}

void rejected(const std::string& path)
{
    bool failed = false;
    try
    {
        rkrobot::LocalSocketGuard guard(path);
    }
    catch (const std::exception&)
    {
        failed = true;
    }
    assert(failed);
}
} // namespace

int main()
{
    char directory[] = "/tmp/rk-socket-guard-XXXXXX";
    assert(mkdtemp(directory));
    const std::string path = std::string(directory) + "/control.sock";
    {
        std::ofstream file(path);
        file << "preserve";
    }
    rejected(path);
    assert(std::filesystem::file_size(path) == 8);
    assert(unlink(path.c_str()) == 0);
    const auto victim = std::string(directory) + "/victim";
    std::ofstream(victim) << "preserve";
    assert(symlink(victim.c_str(), path.c_str()) == 0);
    rejected(path);
    assert(std::filesystem::is_symlink(path) && std::filesystem::file_size(victim) == 8);
    assert(unlink(path.c_str()) == 0);
    {
        rkrobot::LocalSocketGuard first(path);
        rejected(path); // Ownership lock works even before bind/listen.
    }
    int descriptor = bind_socket(path, true);
    rejected(path); // A live legacy listener without a namespace lock is protected.
    assert(std::filesystem::is_socket(path));
    close(descriptor);
    {
        rkrobot::LocalSocketGuard recovered(path);
        assert(!std::filesystem::exists(path));
        descriptor = bind_socket(path, true);
        recovered.mark_bound();
        close(descriptor);
    }
    assert(!std::filesystem::exists(path));
    int ready[2];
    assert(pipe(ready) == 0);
    const auto child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        close(ready[0]);
        rkrobot::LocalSocketGuard guard(path);
        const int listener = bind_socket(path, true);
        guard.mark_bound();
        assert(write(ready[1], "1", 1) == 1);
        close(ready[1]);
        pause();
        close(listener);
        _exit(2);
    }
    close(ready[1]);
    char byte{};
    assert(read(ready[0], &byte, 1) == 1 && byte == '1');
    close(ready[0]);
    assert(kill(child, SIGKILL) == 0);
    int status{};
    assert(waitpid(child, &status, 0) == child && WIFSIGNALED(status));
    {
        rkrobot::LocalSocketGuard recovered(path);
        descriptor = bind_socket(path, true);
        recovered.mark_bound();
        close(descriptor);
    }
    assert(!std::filesystem::exists(path));
    std::filesystem::remove_all(directory);
    std::cout
        << "PASS: regular/symlink/live/duplicate protection, stale recovery and real SIGKILL\n";
}
