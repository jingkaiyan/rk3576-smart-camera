#include "media_stream.hpp"
#include <csignal>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

struct Arguments
{
    rkrobot::StreamOptions stream;
    unsigned duration_ms{5000};
};

Arguments parse(int argc, char** argv)
{
    if (argc < 4 || argc > 6)
    {
        throw std::invalid_argument("usage: media_stream publish|pull host|k7 URL [duration_ms] "
                                    "[camera_device]");
    }
    Arguments result;
    const std::string direction = argv[1];
    const std::string input = argv[2];
    if (direction != "publish" && direction != "pull")
    {
        throw std::invalid_argument("direction must be publish or pull");
    }
    if (input != "host" && input != "k7")
    {
        throw std::invalid_argument("input must be host or k7");
    }
    result.stream.direction =
        direction == "publish" ? rkrobot::StreamDirection::Publish : rkrobot::StreamDirection::Pull;
    result.stream.capture.input = input == "host" ? rkrobot::RecordingInput::HostSynthetic
                                                  : rkrobot::RecordingInput::K7Imx415;
    result.stream.endpoint = argv[3];
    if (argc >= 5)
    {
        const std::string text = argv[4];
        std::size_t consumed = 0;
        const auto value = std::stoul(text, &consumed);
        if (consumed != text.size() || value < 500 || value > 20000)
        {
            throw std::invalid_argument("duration must be 500..20000 milliseconds");
        }
        result.duration_ms = static_cast<unsigned>(value);
    }
    if (argc == 6)
    {
        result.stream.capture.camera_device = argv[5];
    }
    rkrobot::validate_stream_options(result.stream);
    return result;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        const auto args = parse(argc, argv);
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        rkrobot::GstStream stream(args.stream);
        const rkrobot::Operation operation{"stream-cli", 1, 1};
        rkrobot::Spec spec;
        spec.duration_ms = args.duration_ms;
        if (!stream.start(operation, spec))
        {
            throw std::runtime_error("stream task rejected");
        }
        bool cancel_sent = false;
        while (true)
        {
            if (interrupted && !cancel_sent)
            {
                stream.cancel(operation);
                cancel_sent = true;
            }
            for (const auto& event : stream.poll())
            {
                std::cout << event.detail << std::endl;
                if (event.kind == rkrobot::EventKind::Completed
                    || event.kind == rkrobot::EventKind::Stopped
                    || event.kind == rkrobot::EventKind::Failed)
                {
                    const auto state = stream.snapshot();
                    std::cout << "video_buffers=" << state.video_buffers
                              << " audio_buffers=" << state.audio_buffers
                              << " transport_buffers=" << state.transport_buffers
                              << " timestamp_errors=" << state.timestamp_errors << '\n';
                    return event.kind == rkrobot::EventKind::Failed ? 1 : 0;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    catch (const std::exception&)
    {
        // Endpoints may contain secrets; do not print argv or library exception text here.
        std::cerr << "stream configuration or startup failed\n";
        return 1;
    }
}
