#include "dma_frame_ipc.hpp"
#include <sys/socket.h>
#include <unistd.h>
#include <iostream>
#include <stdexcept>
#include <string>

// Deliberate protocol faults, run only against a disposable capture service.
int main(int argc, char** argv)
{
    if (argc != 3)
    {
        return 2;
    }
    const std::string mode = argv[2];
    if (mode != "stale" && mode != "duplicate" && mode != "crash"
        && mode != "slot" && mode != "sequence" && mode != "healthy" && mode != "hang")
    {
        return 2;
    }
    try
    {
        using namespace rkrobot::dmaipc;
        const int socket = rkrobot::dmaipc::connect(argv[1]);
        timeval timeout{5, 0};
        setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        Packet packet;
        packet.width = 1920;
        packet.height = 1080;
        send(socket, packet);
        unsigned frames = 0;
        bool stopping = false;
        for (;;)
        {
            int fd = -1;
            if (receive(socket, packet, fd) != Receive::Message)
            {
                throw std::runtime_error("No frame for fault injection");
            }
            if (fd >= 0)
            {
                close(fd);
            }
            if (packet.kind == Kind::Stop)
            {
                close(socket);
                std::cout << "PASS: healthy session released " << frames << " frames\n";
                return frames >= 60 ? 0 : 1;
            }
            if (packet.kind == Kind::Frame)
            {
                if (mode == "crash" || mode == "hang")
                    break;
                auto release = packet;
                release.kind = Kind::Release;
                if (!frames && mode != "healthy") {
                    auto altered = release;
                    if (mode == "stale") ++altered.generation;
                    if (mode == "slot") altered.slot = (altered.slot + 1) % 8;
                    if (mode == "sequence") ++altered.sequence;
                    send(socket, altered);
                }
                send(socket, release);
                if (++frames >= 60 && !stopping)
                {
                    auto stop = packet;
                    stop.kind = Kind::Stop;
                    stop.slot = 0;
                    send(socket, stop);
                    stopping = true;
                }
            }
        }
        if (mode == "crash")
        {
            _exit(55); // Outstanding lease is intentionally never released.
        }
        sleep(2);
        for (;;)
        {
            int fd = -1;
            const auto status = receive(socket, packet, fd);
            if (fd >= 0)
            {
                close(fd);
            }
            if (status == Receive::Empty)
            {
                throw std::runtime_error("Service did not reject fault");
            }
            if (status == Receive::Closed)
            {
                break;
            }
        }
        close(socket);
        std::cout << "PASS: service disconnected the invalid lease session\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
