#include "srt_control.hpp"
#include <gst/gst.h>
#include <csignal>
#include <chrono>
#include <iostream>
#include <thread>

namespace
{
volatile std::sig_atomic_t stopped = 0;

void stop(int)
{
    stopped = 1;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr << "usage: srt_control TOKEN_FILE\n";
        return 2;
    }
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    gst_init(&argc, &argv);
    try
    {
        rkrobot::SrtControl server(argv[1]);
        while (!stopped)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
