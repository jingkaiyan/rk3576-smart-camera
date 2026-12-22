#include "dma_frame_ipc.hpp"
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <vector>
#include <poll.h>
#include <chrono>

namespace rkrobot::dmaipc
{
CreditWaitResult wait_for_frame_credit(const std::array<int, 2>& sockets,
                                      const std::function<bool()>& available,
                                      const std::function<void()>& drain)
{
    const auto began = std::chrono::steady_clock::now();
    const auto deadline = began + std::chrono::milliseconds(8);
    while (!available() && std::chrono::steady_clock::now() < deadline)
    {
        std::array<pollfd, 2> pending{};
        for (std::size_t i = 0; i < sockets.size(); ++i)
            pending[i] = {sockets[i], POLLIN, 0};
        if (poll(pending.data(), pending.size(), 1) < 0 && errno != EINTR)
            throw std::runtime_error("Cannot wait for DMA release");
        drain();
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - began).count();
    return {available(), static_cast<std::uint64_t>(elapsed)};
}

void bind_private(int socket, const char* path)
{
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (std::strlen(path) >= sizeof(address.sun_path))
    {
        throw std::runtime_error("DMA IPC socket path too long");
    }
    std::strcpy(address.sun_path, path);
    if (bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)))
    {
        throw std::runtime_error("Cannot bind DMA capture socket");
    }
    if (chmod(path, 0600))
    {
        throw std::runtime_error("Cannot make DMA capture socket private");
    }
}

void require_peer(int socket)
{
    ucred peer{};
    socklen_t size = sizeof(peer);
    if (getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &peer, &size) || peer.uid != geteuid())
    {
        throw std::runtime_error("DMA IPC requires a same-UID peer");
    }
}

int connect(const char* path)
{
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (std::strlen(path) >= sizeof(address.sun_path))
    {
        throw std::runtime_error("DMA IPC socket path too long");
    }
    std::strcpy(address.sun_path, path);
    const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        throw std::runtime_error("Cannot open DMA IPC socket");
    }
    try
    {
        if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)))
        {
            throw std::runtime_error("Cannot connect DMA capture service");
        }
        require_peer(fd);
    }
    catch (...)
    {
        close(fd);
        throw;
    }
    return fd;
}

void send(int socket, const Packet& packet, int dma_fd)
{
    iovec data{const_cast<Packet*>(&packet), sizeof(packet)};
    msghdr message{};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    if (dma_fd >= 0)
    {
        message.msg_control = control;
        message.msg_controllen = sizeof(control);
        auto* cmsg = CMSG_FIRSTHDR(&message);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(cmsg), &dma_fd, sizeof(int));
    }
    ssize_t written;
    do
    {
        written = sendmsg(socket, &message, MSG_NOSIGNAL | MSG_DONTWAIT);
    } while (written < 0 && errno == EINTR);
    if (written != sizeof(packet))
    {
        throw std::runtime_error("DMA IPC send failed or queue full");
    }
}

Receive receive(int socket, Packet& packet, int& received_fd, bool nonblocking)
{
    received_fd = -1;
    iovec data{&packet, sizeof(packet)};
    alignas(cmsghdr) char control[CMSG_SPACE(4 * sizeof(int))]{};
    msghdr message{};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    ssize_t size;
    do
    {
        size = recvmsg(socket, &message, MSG_CMSG_CLOEXEC | (nonblocking ? MSG_DONTWAIT : 0));
    } while (size < 0 && errno == EINTR);
    if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
    {
        return Receive::Empty;
    }
    if (size < 0)
    {
        throw std::runtime_error("DMA IPC receive failed");
    }
    std::vector<int> descriptors;
    for (auto* cmsg = CMSG_FIRSTHDR(&message); cmsg; cmsg = CMSG_NXTHDR(&message, cmsg))
    {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS)
        {
            const auto count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (unsigned i = 0; i < count; ++i)
            {
                int fd;
                std::memcpy(&fd, CMSG_DATA(cmsg) + i * sizeof(int), sizeof(int));
                descriptors.push_back(fd);
            }
        }
    }
    // A zero-length seqpacket can still carry descriptors. Parse and close
    // ancillary data before treating an empty read as a disconnected peer.
    if (size == 0 && descriptors.empty())
    {
        return Receive::Closed;
    }
    const bool registration = packet.kind == Kind::Register;
    if (size != sizeof(packet) || (message.msg_flags & (MSG_CTRUNC | MSG_TRUNC))
        || packet.magic != 0x524b444d || packet.version != 2 || unsigned(packet.kind) < 1
        || unsigned(packet.kind) > 5 || descriptors.size() != (registration ? 1u : 0u))
    {
        for (int fd : descriptors)
        {
            close(fd);
        }
        throw std::runtime_error("Invalid DMA IPC packet or descriptor count");
    }
    if (registration)
    {
        received_fd = descriptors.front();
    }
    return Receive::Message;
}
} // namespace rkrobot::dmaipc
