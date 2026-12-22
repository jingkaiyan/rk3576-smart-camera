// The K7 owns the tailnet address. Keep one UDP mapping per client tuple so
// SRT on the lab host can authenticate and expire each allocation separately.
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <array>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <cstdlib>

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

namespace
{
struct Client
{
    sockaddr_in address{};
    Clock::time_point seen{};
};

int udp()
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd >= 0)
    {
        int bytes = 1024 * 1024;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
    }
    return fd;
}

bool same(const sockaddr_in& a, const sockaddr_in& b)
{
    return a.sin_port == b.sin_port && a.sin_addr.s_addr == b.sin_addr.s_addr;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 4)
    {
        return 2;
    }
    sockaddr_in local{}, upstream{};
    local.sin_family = upstream.sin_family = AF_INET;
    const int port = std::atoi(argv[3]);
    if (port < 34610 || port > 34612) return 2;
    local.sin_port = upstream.sin_port = htons(port);
    if (inet_pton(AF_INET, argv[1], &local.sin_addr) != 1
        || (ntohl(local.sin_addr.s_addr) & 0xffc00000U) != 0x64400000U
        || inet_pton(AF_INET, argv[2], &upstream.sin_addr) != 1)
    {
        return 2;
    }
    std::array<pollfd, 17> fds{};
    std::array<Client, 17> clients{};
    for (auto& p : fds)
    {
        p = {-1, POLLIN, 0};
    }
    auto listener = udp();
    if (listener < 0
        || setsockopt(listener, SOL_SOCKET, SO_BINDTODEVICE, "k7tail0", sizeof("k7tail0")) < 0
        || bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0)
    {
        perror("SRT tailnet socket");
        return 1;
    }
    fds[0].fd = listener;
    std::array<unsigned char, 4096> data{};
    for (;;)
    {
        if (poll(fds.data(), fds.size(), 1000) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return 1;
        }
        auto now = Clock::now();
        for (size_t i = 0; i < fds.size(); ++i)
        {
            auto& p = fds[i];
            if (p.fd < 0)
            {
                continue;
            }
            if (i && (now - clients[i].seen > 120s || (p.revents & (POLLERR | POLLHUP | POLLNVAL))))
            {
                close(p.fd);
                p.fd = -1;
                continue;
            }
            if (!(p.revents & POLLIN))
            {
                continue;
            }
            for (int burst = 0; burst < 64; ++burst)
            {
                sockaddr_in src{};
                socklen_t len = sizeof(src);
                auto count = recvfrom(p.fd,
                                      data.data(),
                                      data.size(),
                                      MSG_TRUNC,
                                      reinterpret_cast<sockaddr*>(&src),
                                      &len);
                if (count < 0)
                {
                    break;
                }
                if (count < 4 || static_cast<size_t>(count) > data.size())
                {
                    continue;
                }
                if (i)
                {
                    sendto(listener,
                           data.data(),
                           count,
                           0,
                           reinterpret_cast<sockaddr*>(&clients[i].address),
                           sizeof(src));
                    continue;
                }
                size_t slot = 0;
                for (size_t j = 1; j < fds.size(); ++j)
                {
                    if (fds[j].fd < 0)
                    {
                        if (!slot)
                        {
                            slot = j;
                        }
                    }
                    else if (same(src, clients[j].address))
                    {
                        slot = j;
                        break;
                    }
                }
                if (!slot)
                {
                    continue;
                }
                if (fds[slot].fd < 0)
                {
                    // Admit only SRT induction handshakes with an unassigned destination socket.
                    if (count < 64 || data[0] != 0x80 || data[1] != 0 || data[12] || data[13]
                        || data[14] || data[15] || data[39] != 1)
                    {
                        continue;
                    }
                    int fd = udp();
                    if (fd < 0)
                    {
                        continue;
                    }
                    if (connect(fd, reinterpret_cast<sockaddr*>(&upstream), sizeof(upstream)) < 0)
                    {
                        close(fd);
                        continue;
                    }
                    fds[slot] = {fd, POLLIN, 0};
                    clients[slot].address = src;
                }
                clients[slot].seen = now;
                send(fds[slot].fd, data.data(), count, 0);
            }
        }
    }
}
