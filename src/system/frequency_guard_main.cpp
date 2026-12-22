#include "frequency_linux_port.hpp"
#include "resource_governor.hpp"
#include <cerrno>
#include <csignal>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace
{
volatile std::sig_atomic_t stopping = 0;
constexpr const char* socket_path = "/run/rk3576-frequency/control.sock";

void stop(int)
{
    stopping = 1;
}

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

void notify(const char* message)
{
    const auto* path = std::getenv("NOTIFY_SOCKET");
    if (!path || std::strlen(path) >= sizeof(sockaddr_un::sun_path))
    {
        return;
    }
    const int descriptor = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (descriptor < 0)
    {
        return;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strcpy(address.sun_path, path);
    const auto length = offsetof(sockaddr_un, sun_path) + std::strlen(path) + 1;
    if (address.sun_path[0] == '@')
    {
        address.sun_path[0] = '\0';
    }
    sendto(descriptor,
           message,
           std::strlen(message),
           MSG_NOSIGNAL,
           reinterpret_cast<sockaddr*>(&address),
           length);
    close(descriptor);
}

class Server
{
  public:
    int listener{-1}, client{-1};

    Server()
    {
        struct stat state
        {
        };

        require(lstat("/run/rk3576-frequency", &state) == 0 && S_ISDIR(state.st_mode)
                    && state.st_uid == 0 && (state.st_mode & 0022) == 0,
                "Untrusted frequency runtime directory");
        if (lstat(socket_path, &state) == 0)
        {
            require(S_ISSOCK(state.st_mode) && state.st_uid == 0,
                    "Existing frequency endpoint is not an owned socket");
            require(unlink(socket_path) == 0, "Cannot remove stale frequency endpoint");
        }
        else
        {
            require(errno == ENOENT, "Cannot inspect frequency endpoint");
        }
        listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        require(listener >= 0, "Cannot create frequency endpoint");
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::strcpy(address.sun_path, socket_path);
        require(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0
                    && chmod(socket_path, 0660) == 0 && listen(listener, 4) == 0,
                "Cannot bind frequency endpoint");
    }

    ~Server()
    {
        if (client >= 0)
        {
            close(client);
        }
        if (listener >= 0)
        {
            close(listener);
        }
        unlink(socket_path);
    }
};
} // namespace

int main(int argc, char** argv)
{
    try
    {
        require(argc == 1 || (argc == 2 && std::string(argv[1]) == "--recover"),
                "usage: frequency_guard [--recover]");
        rkrobot::LinuxFrequencyPort port;
        rkrobot::FrequencyLease lease(port);
        lease.recover();
        if (argc == 2)
        {
            std::cout << lease.state() << '\n';
            return 0;
        }
        Server server;
        std::signal(SIGTERM, stop);
        std::signal(SIGINT, stop);
        rkrobot::LinuxResourceSampler sampler;
        rkrobot::ResourceGovernor governor;
        auto next_sample = rkrobot::ResourceClock::time_point{};
        notify("READY=1");
        while (!stopping)
        {
            const auto now = rkrobot::ResourceClock::now();
            if (now >= next_sample)
            {
                governor.observe(sampler.read(), now);
                next_sample = now + std::chrono::seconds(1);
                notify("WATCHDOG=1");
            }
            const bool healthy = governor.decision(rkrobot::ResourceClock::now()).admit_new;
            lease.tick(now);
            if (!healthy && lease.active())
            {
                lease.release();
            }
            pollfd events[2]{{server.listener, POLLIN, 0}, {server.client, POLLIN, 0}};
            const auto ready = poll(events, 2, 100);
            if (ready < 0 && errno == EINTR)
            {
                continue;
            }
            require(ready >= 0, "Frequency poll failed");
            if (events[1].revents & (POLLIN | POLLHUP | POLLERR))
            {
                char command[16]{};
                const auto size =
                    recv(server.client, command, sizeof(command), MSG_DONTWAIT | MSG_TRUNC);
                if (size != 1 || (command[0] != 'B' && command[0] != 'I' && command[0] != 'S'))
                {
                    lease.release();
                    close(server.client);
                    server.client = -1;
                    continue;
                }
                if (command[0] == 'I')
                {
                    lease.release();
                }
                if (command[0] == 'B' && healthy)
                {
                    lease.renew(rkrobot::FrequencyClock::now());
                }
                const auto response =
                    command[0] == 'B' && !healthy ? std::string("ResourceLimited") : lease.state();
                if (send(server.client,
                         response.data(),
                         response.size(),
                         MSG_NOSIGNAL | MSG_DONTWAIT)
                    != ssize_t(response.size()))
                {
                    lease.release();
                    close(server.client);
                    server.client = -1;
                }
            }
            if (events[0].revents & POLLIN)
            {
                const int peer =
                    accept4(server.listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (peer >= 0)
                {
                    ucred credentials{};
                    socklen_t size = sizeof(credentials);
                    if (getsockopt(peer, SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0
                        || credentials.uid != 1000 || server.client >= 0)
                    {
                        send(peer, "Denied", 6, MSG_NOSIGNAL | MSG_DONTWAIT);
                        close(peer);
                    }
                    else
                    {
                        server.client = peer;
                    }
                }
            }
        }
        lease.release();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Frequency guard: " << error.what() << '\n';
        return 1; // systemd ExecStopPost recovers persisted intent before restart.
    }
}
