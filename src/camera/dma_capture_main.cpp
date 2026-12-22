#include "dma_frame_ipc.hpp"
#include <gst/gst.h>
#include <iostream>
#include <cstdlib>
#include <fcntl.h>
#include <stdexcept>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        std::cerr << "usage: dma_capture_service SOCKET SECONDS (0 = continuous)\n";
        return 2;
    }
    try
    {
        const auto seconds = std::stoul(argv[2]);
        if (seconds > 86400)
        {
            throw std::runtime_error("Invalid duration");
        }
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        std::signal(SIGPIPE, SIG_IGN);
        const char* ready = std::getenv("RKROBOT_DMA_READY_FD");
        const int ready_fd = ready ? std::stoi(ready) : -1;
        if (ready_fd >= 0 && fcntl(ready_fd, F_SETFD, FD_CLOEXEC) < 0)
        {
            throw std::runtime_error("Invalid capture readiness descriptor");
        }
        gst_init(nullptr, nullptr);
        return rkrobot::dmaipc::run_service(argv[1], seconds, &interrupted, ready_fd);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
