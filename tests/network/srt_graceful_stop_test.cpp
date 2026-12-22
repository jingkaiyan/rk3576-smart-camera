#include "media_stream.hpp"
#include <chrono>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <thread>

int main(int argc, char** argv)
{
    try
    {
        if (argc != 2)
        {
            throw std::invalid_argument("Expected isolated SRT endpoint");
        }
        rkrobot::StreamOptions options;
        options.endpoint = argv[1];
        options.continuous = options.graceful_stop = true;
        rkrobot::GstStream stream(options);
        const rkrobot::Operation operation{"graceful-stop", 1, 1};
        rkrobot::Spec spec;
        spec.duration_ms = 0;
        if (!stream.start(operation, spec))
        {
            throw std::runtime_error("Start rejected");
        }
        const auto deadline = rkrobot::Clock::now() + std::chrono::seconds(12);
        std::optional<rkrobot::Clock::time_point> running, stopped;
        bool finalizing = false;
        while (rkrobot::Clock::now() < deadline)
        {
            const auto now = rkrobot::Clock::now();
            if (running && !stopped && now - *running > std::chrono::milliseconds(1500))
            {
                stopped = now;
                stream.cancel(operation);
            }
            for (const auto& event : stream.poll())
            {
                if (event.kind == rkrobot::EventKind::Started)
                {
                    running = now;
                }
                if (event.kind == rkrobot::EventKind::Finalizing)
                {
                    finalizing = true;
                }
                if (event.kind == rkrobot::EventKind::Failed
                    || event.kind == rkrobot::EventKind::Completed)
                {
                    throw std::runtime_error("User stop produced wrong terminal state: "
                                             + event.detail);
                }
                if (event.kind == rkrobot::EventKind::Stopped)
                {
                    const auto status = stream.snapshot();
                    if (!stopped || !finalizing || !status.stop_drained || !status.tail_settled
                        || now - *stopped > std::chrono::seconds(5))
                    {
                        throw std::runtime_error("Stop failed its bounded drain contract");
                    }
                    std::cout << "hevc_drain=ok" << " video_buffers=" << status.video_buffers
                              << " graceful_stop_ms="
                              << std::chrono::duration_cast<std::chrono::milliseconds>(now
                                                                                       - *stopped)
                                     .count()
                              << '\n';
                    return 0;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        throw std::runtime_error("Graceful stop deadline exceeded");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
