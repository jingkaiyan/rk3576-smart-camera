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
            throw std::invalid_argument("Expected a loopback SRT endpoint");
        }
        rkrobot::StreamOptions options;
        options.endpoint = argv[1];
        rkrobot::GstStream stream(options);
        const rkrobot::Operation operation{"tail-cancellation", 1, 1};
        rkrobot::Spec spec;
        spec.duration_ms = 1000;
        if (!stream.start(operation, spec))
        {
            throw std::runtime_error("Test publish rejected");
        }
        const auto deadline = rkrobot::Clock::now() + std::chrono::seconds(8);
        std::optional<rkrobot::Clock::time_point> cancelled;
        while (rkrobot::Clock::now() < deadline)
        {
            if (!cancelled && stream.snapshot().phase == "Settling")
            {
                cancelled = rkrobot::Clock::now();
                stream.cancel(operation);
            }
            for (const auto& event : stream.poll())
            {
                if (event.kind == rkrobot::EventKind::Failed
                    || event.kind == rkrobot::EventKind::Completed)
                {
                    throw std::runtime_error("Cancellation test ended in wrong terminal state");
                }
                if (event.kind == rkrobot::EventKind::Stopped)
                {
                    const auto elapsed =
                        cancelled ? rkrobot::Clock::now() - *cancelled : std::chrono::seconds(8);
                    if (!cancelled || elapsed >= std::chrono::milliseconds(500))
                    {
                        throw std::runtime_error("Tail cancellation exceeded 500 ms");
                    }
                    std::cout
                        << "settling_cancel_ms="
                        << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
                        << '\n';
                    return 0;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        throw std::runtime_error("Tail cancellation test deadline exceeded");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
