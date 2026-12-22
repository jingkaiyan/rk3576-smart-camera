#include "publish_recovery.hpp"
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

void report(rkrobot::RecoveringPublish& stream)
{
    const auto status = stream.recovery_status();
    const auto media = stream.snapshot();
    std::cout << "{\"phase\":\"" << status.phase << "\",\"attempts\":" << status.attempts
              << ",\"retries\":" << status.retries
              << ",\"generation\":" << status.attempt_generation
              << ",\"video_buffers\":" << media.video_buffers
              << ",\"audio_buffers\":" << media.audio_buffers
              << ",\"ignored_events\":" << status.ignored_events << "}" << std::endl;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc != 2)
        {
            throw std::invalid_argument("endpoint required");
        }
        rkrobot::StreamOptions options;
        options.continuous = true;
        options.endpoint = argv[1];
        // Always synthetic: no shared camera/audio source, no K7 hardware input.
        rkrobot::RecoveringPublish stream(options,
                                          [](const rkrobot::StreamOptions& attempt)
                                          {
                                              return std::make_unique<rkrobot::GstStream>(attempt);
                                          });
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        const rkrobot::Operation user{"recovery-probe", 1, 1};
        if (!stream.start(user, {}))
        {
            return 1;
        }
        std::string phase;
        unsigned attempts = 0;
        const auto began = rkrobot::Clock::now();
        bool cancel_sent = false;
        while (true)
        {
            if (!cancel_sent
                && (interrupted || rkrobot::Clock::now() - began > std::chrono::seconds(25)))
            {
                stream.cancel(user);
                cancel_sent = true;
            }
            const auto events = stream.poll();
            const auto status = stream.recovery_status();
            if (status.phase != phase || status.attempts != attempts)
            {
                report(stream);
                phase = status.phase;
                attempts = status.attempts;
            }
            for (const auto& event : events)
            {
                if (event.kind == rkrobot::EventKind::Stopped
                    || event.kind == rkrobot::EventKind::Failed)
                {
                    return event.kind == rkrobot::EventKind::Stopped ? 0 : 1;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    catch (const std::exception&)
    {
        std::cerr << "synthetic recovery probe configuration or runtime failed\n";
        return 1;
    }
}
