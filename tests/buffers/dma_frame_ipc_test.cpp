#include "dma_frame_ipc.hpp"
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <array>
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace
{
using namespace rkrobot::dmaipc;

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

unsigned descriptor_count()
{
    auto* directory = opendir("/proc/self/fd");
    require(directory, "Cannot inspect descriptors");
    unsigned count = 0;
    while (readdir(directory))
    {
        ++count;
    }
    closedir(directory);
    return count;
}

void malformed(int sender,
               int receiver,
               const Packet& packet,
               unsigned count,
               bool oversized,
               bool empty = false)
{
    const int fd = memfd_create("ipc-test", MFD_CLOEXEC);
    std::array<int, 8> fds;
    fds.fill(fd);
    std::array<char, sizeof(Packet) + 1> bytes{};
    std::memcpy(bytes.data(), &packet, sizeof(packet));
    iovec data{bytes.data(), empty ? 0 : sizeof(Packet) + unsigned(oversized)};
    alignas(cmsghdr) char ancillary[CMSG_SPACE(8 * sizeof(int))]{};
    msghdr message{};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    if (count)
    {
        message.msg_control = ancillary;
        message.msg_controllen = CMSG_SPACE(count * sizeof(int));
        auto* header = CMSG_FIRSTHDR(&message);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type = SCM_RIGHTS;
        header->cmsg_len = CMSG_LEN(count * sizeof(int));
        std::memcpy(CMSG_DATA(header), fds.data(), count * sizeof(int));
    }
    require(sendmsg(sender, &message, 0) >= 0, "Cannot send malformed fixture");
    close(fd);
    const auto before = descriptor_count();
    Packet result;
    int received = -1;
    bool rejected = false;
    try
    {
        receive(receiver, result, received);
    }
    catch (const std::runtime_error&)
    {
        rejected = true;
    }
    require(rejected, "Malformed packet accepted");
    require(descriptor_count() == before, "Rejected ancillary descriptors leaked");
}
} // namespace

int main()
{
    try
    {
        require(max_capture_buffer_count - shared_frame_limit == 2, "Capture headroom lost");
        require(!frame_credit_available(consumer_frame_limit, 8, true, max_capture_buffer_count), "Consumer limit exceeded");
        require(!frame_credit_available(2, shared_frame_limit, false, max_capture_buffer_count), "Capture headroom exhausted");
        require(frame_credit_available(2, shared_frame_limit, true, max_capture_buffer_count), "Shared slot counted twice");
        for (const unsigned pool : {8u, 10u, 12u})
        {
            const auto shared = pool - 2;
            require(!frame_credit_available(1, shared, false, pool), "Reserved slots admitted");
            require(frame_credit_available(1, shared, true, pool), "Shared physical slot recounted");
            require(!frame_credit_available(8, 2, true, pool), "Consumer cap bypassed");
        }
        require(frame_credit_available(5, 5, false, 8), "Sixth safe lease rejected");
        require(!frame_credit_available(6, 6, true, 8), "Eight-slot consumer cap bypassed");
        // Release arrives after the initial empty read. Use a real seqpacket
        // socket and inject at the first poll/drain boundary, without sleep races.
        int late[2];
        require(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, late) == 0, "late socketpair");
        unsigned held = consumer_frame_limit, drains = 0;
        const std::array<int, 2> wait_sockets{late[0], -1};
        Packet release;
        release.kind = Kind::Release;
        release.generation = 77;
        release.token = 42;
        auto available = [&] { return frame_credit_available(held, held, true, max_capture_buffer_count); };
        auto recovered = wait_for_frame_credit(wait_sockets, available, [&]
        {
            if (++drains == 1)
                send(late[1], release);
            Packet message; int fd = -1;
            if (receive(late[0], message, fd, true) == Receive::Message)
            {
                require(fd == -1 && message.kind == Kind::Release
                            && message.generation == 77 && message.token == 42,
                        "Invalid late release");
                --held;
            }
        });
        require(recovered.recovered && held == consumer_frame_limit - 1 && drains == 1,
                "Late ACK did not restore real frame credit");
        held = consumer_frame_limit;
        bool sent = false;
        // Start the synthetic delay inside the wait interval. Constructing
        // std::function before entry must not count toward the 3 ms ACK.
        std::chrono::steady_clock::time_point began{};
        const auto delayed = wait_for_frame_credit(wait_sockets, [&] {
            if (began == std::chrono::steady_clock::time_point{})
                began = std::chrono::steady_clock::now();
            return available();
        }, [&]
        {
            if (!sent && std::chrono::steady_clock::now() - began >= std::chrono::milliseconds(3))
            {
                send(late[1], release);
                sent = true;
            }
            Packet message; int fd = -1;
            if (receive(late[0], message, fd, true) == Receive::Message)
            {
                require(fd == -1 && message.kind == Kind::Release && message.token == 42,
                        "Invalid delayed release");
                --held;
            }
        });
        require(delayed.recovered && held == consumer_frame_limit - 1 && delayed.elapsed_us >= 3000,
                "Three millisecond ACK not recovered");
        held = consumer_frame_limit;
        auto expired = wait_for_frame_credit(wait_sockets, available, [&]
        {
            Packet message; int fd = -1;
            require(receive(late[0], message, fd, true) == Receive::Empty,
                    "Timeout test unexpectedly received a release");
        });
        require(!expired.recovered && held == consumer_frame_limit && expired.elapsed_us >= 8000,
                "Timeout invented credit or released an owned frame");
        close(late[0]); close(late[1]);
        std::cout << "PASS: late ACK recovered; missing ACK leaves quota unchanged\n";
        int sockets[2];
        require(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) == 0, "socketpair");
        require_peer(sockets[0]);
        Packet packet;
        int imported = -1;
        require(receive(sockets[0], packet, imported, true) == Receive::Empty, "Empty queue");
        const int original = memfd_create("shared-buffer", MFD_CLOEXEC);
        require(original >= 0 && ftruncate(original, 4096) == 0, "Allocate shared fixture");
        const auto child = fork();
        require(child >= 0, "fork");
        if (child == 0)
        {
            close(sockets[0]);
            close(original);
            try
            {
                require(receive(sockets[1], packet, imported) == Receive::Message, "Child receive");
                require((fcntl(imported, F_GETFD) & FD_CLOEXEC) != 0, "Missing CLOEXEC");
                auto* data = static_cast<char*>(
                    mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, imported, 0));
                require(data != MAP_FAILED, "Child mapping");
                std::strcpy(data, "same backing storage");
                munmap(data, 4096);
                close(imported);
                packet.kind = Kind::Release;
                rkrobot::dmaipc::send(sockets[1], packet);
                close(sockets[1]);
                _exit(0);
            }
            catch (...)
            {
                _exit(1);
            }
        }
        close(sockets[1]);
        packet.kind = Kind::Register;
        packet.token = 42;
        rkrobot::dmaipc::send(sockets[0], packet, original);
        require(receive(sockets[0], packet, imported) == Receive::Message && packet.token == 42,
                "Release identity");
        char text[32]{};
        require(pread(original, text, sizeof(text), 0) > 0
                    && std::string(text) == "same backing storage",
                "Backing store differs");
        int status = 0;
        waitpid(child, &status, 0);
        require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "Child failed");
        require(receive(sockets[0], packet, imported) == Receive::Closed, "Closed peer");
        close(sockets[0]);
        close(original);
        require(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) == 0, "socketpair");
        packet = Packet{};
        packet.kind = Kind::Register;
        malformed(sockets[0], sockets[1], packet, 0, false);
        malformed(sockets[0], sockets[1], packet, 2, false);
        malformed(sockets[0], sockets[1], packet, 8, false);
        malformed(sockets[0], sockets[1], packet, 1, true);
        malformed(sockets[0], sockets[1], packet, 1, false, true);
        packet.version = 1;
        malformed(sockets[0], sockets[1], packet, 1, false);
        packet.version = 99;
        malformed(sockets[0], sockets[1], packet, 1, false);
        packet = Packet{};
        malformed(sockets[0], sockets[1], packet, 1, false);
        packet.kind = static_cast<Kind>(77);
        malformed(sockets[0], sockets[1], packet, 0, false);
        close(sockets[0]);
        close(sockets[1]);
        std::cout
            << "PASS: cross-process backing, CLOEXEC, EOF, packet validation, descriptor cleanup\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
