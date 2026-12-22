#include "dma_frame_ipc.hpp"
#include "local_socket_guard.hpp"
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
void require(bool value, const char* reason)
{
    if (!value)
    {
        throw std::runtime_error(reason);
    }
}

int bind(const std::string& path, rkrobot::LocalSocketGuard& guard)
{
    const auto fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    require(fd >= 0, "Create socket");
    rkrobot::dmaipc::bind_private(fd, path.c_str());
    guard.mark_bound();
    require(listen(fd, 2) == 0, "Listen");
    return fd;
}
} // namespace

int main()
{
    char name[] = "/tmp/dma-socket-XXXXXX";
    const auto* temporary = mkdtemp(name);
    if (!temporary)
    {
        return 1;
    }
    const std::string path = std::string(temporary) + "/camera.sock";
    pid_t child = -1;
    try
    {
        int ready[2];
        require(pipe(ready) == 0, "Readiness pipe");
        child = fork();
        require(child >= 0, "Fork");
        if (child == 0)
        {
            close(ready[0]);
            rkrobot::LocalSocketGuard guard(path);
            const int fd = bind(path, guard);
            const char value = 'R';
            require(write(ready[1], &value, 1) == 1, "Notify parent");
            close(ready[1]);
            (void)fd;
            for (;;)
            {
                pause();
            }
        }
        close(ready[1]);
        char value = 0;
        require(read(ready[0], &value, 1) == 1 && value == 'R', "Wait for socket");
        close(ready[0]);

        struct stat metadata
        {
        };

        require(lstat(path.c_str(), &metadata) == 0 && (metadata.st_mode & 0777) == 0600,
                "Socket must be created private for stale-path recovery");
        kill(child, SIGKILL);
        require(waitpid(child, nullptr, 0) == child, "Reap killed producer");
        child = -1;
        {
            // The STREAM liveness probe must also recover our stale SEQPACKET socket.
            rkrobot::LocalSocketGuard recovered(path);
            const int fd = bind(path, recovered);
            const int client = rkrobot::dmaipc::connect(path.c_str());
            close(client);
            close(fd);
        }
        require(access(path.c_str(), F_OK) != 0, "Normal teardown did not unlink socket");
        unlink((path + ".owner").c_str());
        rmdir(temporary);
        std::cout << "PASS: SIGKILL leaves a private socket that is safely recovered\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        if (child > 0)
        {
            kill(child, SIGKILL);
            waitpid(child, nullptr, 0);
        }
        unlink(path.c_str());
        unlink((path + ".owner").c_str());
        rmdir(temporary);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
