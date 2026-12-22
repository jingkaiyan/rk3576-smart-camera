#include "gst_stalled_consumer.hpp"
#include "gst_shared_consumer.hpp"
#include "gst_av_sync_measurement.hpp"
#include "media_recorder.hpp"
#include "media_stream.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>

namespace
{
using Clock = std::chrono::steady_clock;

void require(bool condition, const char* text)
{
    if (!condition)
    {
        throw std::runtime_error(text);
    }
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(nullptr, nullptr);
    try
    {
        std::string uri, directory, ready;
        bool hardware = false;
        for (int index = 1; index < argc; ++index)
        {
            const std::string key = argv[index];
            if (key == "--k7")
            {
                hardware = true;
            }
            else if ((key == "--uri" || key == "--directory" || key == "--ready-file")
                     && index + 1 < argc)
            {
                const std::string value = argv[++index];
                if (key == "--uri")
                {
                    uri = value;
                }
                else if (key == "--directory")
                {
                    directory = value;
                }
                else
                {
                    ready = value;
                }
            }
            else
            {
                throw std::invalid_argument("Unknown or incomplete fanout probe option");
            }
        }
        require(!directory.empty() && !ready.empty(),
                "Output directory and readiness file required");
        rkrobot::StreamOptions input;
        input.direction = rkrobot::StreamDirection::Pull;
        input.endpoint = uri;
        input.capture.input =
            hardware ? rkrobot::RecordingInput::K7Imx415 : rkrobot::RecordingInput::HostSynthetic;
        require(rkrobot::validate_stream_options(input) == rkrobot::StreamProtocol::Srt,
                "SRT required");
        auto source =
            std::make_shared<rkrobot::SharedVideoSource>(input, rkrobot::SrtTiming::PreservePts);
        rkrobot::GstAvSyncSnapshot measured;
        rkrobot::RecordingSnapshot recorded;
        unsigned peak_video = 0, peak_audio = 0, bounds_checks = 0;
        std::int64_t release_ms = 0;
        {
            rkrobot::GstAvSyncMeasurement observation;
            rkrobot::GstSharedConsumer preview;
            observation.attach(preview.get());
            preview.start(source);
            rkrobot::RecorderOptions options;
            options.capture.input = input.capture.input;
            options.capture.shared_video = source;
            options.capture.network_audio = true;
            rkrobot::GstRecorder recorder(directory, options);
            rkrobot::Spec spec;
            spec.duration_ms = hardware ? 20000 : 0;
            if (!hardware)
            {
                spec.video_buffers = 600;
                spec.audio_buffers = 1000;
            }
            const rkrobot::Operation operation{"network-fanout", 1, 1};
            require(recorder.start(operation, spec), "Recording start rejected");
            auto stalled = std::make_unique<rkrobot::GstStalledConsumer>();
            stalled->start(source);
            std::ofstream signal(ready);
            signal << "ready\n";
            signal.close();
            require(bool(signal), "Readiness write failed");
            const auto started = Clock::now();
            bool stopping = false, complete = false;
            auto stop_after = Clock::time_point::max();
            while (Clock::now() - started < std::chrono::seconds(15))
            {
                source->check();
                preview.check();
                const auto status = source->snapshot();
                peak_video = std::max(peak_video, status.subscribers);
                peak_audio = std::max(peak_audio, status.audio_subscribers);
                if (Clock::now() - started > std::chrono::seconds(1) && status.frames >= 30
                    && status.audio_frames >= 40)
                {
                    stalled->check_bounds();
                    ++bounds_checks;
                }
                const auto content = observation.snapshot(0, 40);
                if (content.content.passed && stop_after == Clock::time_point::max())
                {
                    stop_after = Clock::now() + std::chrono::milliseconds(250);
                }
                if (!stopping && Clock::now() >= stop_after)
                {
                    require(recorder.stop(operation), "Graceful recording stop rejected");
                    stopping = true;
                }
                for (const auto& event : recorder.poll())
                {
                    require(event.kind != rkrobot::EventKind::Failed, event.detail.c_str());
                    if (event.kind == rkrobot::EventKind::Completed)
                    {
                        require(event.committed, "Recording was not durably published");
                        complete = true;
                    }
                }
                if (complete)
                {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            require(complete, "Concurrent recording deadline exceeded");
            recorded = recorder.snapshot();
            measured = observation.snapshot(0, 40);
            require(measured.content.passed && measured.video_frames >= 100,
                    "Healthy consumer failed content/progress gate");
            require(recorded.timestamp_errors == 0 && recorded.encoded_video_buffers >= 100,
                    "Recording timestamp/progress gate failed");
            require(peak_video == 3 && peak_audio == 3 && bounds_checks > 0,
                    "Three consumers were not exercised together");
            const auto release = Clock::now();
            stalled.reset();
            release_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - release)
                    .count();
            require(release_ms < 1000, "Blocked consumer release exceeded budget");
            preview.stop();
        }
        const auto released = source->snapshot();
        require(!released.subscribers && !released.audio_subscribers && !released.delivery_errors,
                "Consumer teardown was incomplete");
        require(source->close(), "Shared source close failed");
        // Artifacts are generated internally with a restricted ASCII basename.
        std::cout << "{\"passed\":true,\"peak_video_subscribers\":" << peak_video
                  << ",\"peak_audio_subscribers\":" << peak_audio
                  << ",\"preview_frames\":" << measured.video_frames
                  << ",\"encoded_video_buffers\":" << recorded.encoded_video_buffers
                  << ",\"encoded_audio_buffers\":" << recorded.encoded_audio_buffers
                  << ",\"blocked_release_ms\":" << release_ms
                  << ",\"bounds_checks\":" << bounds_checks << ",\"artifact\":\""
                  << recorded.artifact << "\"}\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
