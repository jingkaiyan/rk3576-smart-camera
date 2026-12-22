#include "gst_av_sync_measurement.hpp"
#include "gst_shared_consumer.hpp"
#include "shared_video_source.hpp"
#include "media_stream.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

namespace
{
void print_array(const std::vector<double>& values)
{
    std::cout << '[';
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        if (index)
        {
            std::cout << ',';
        }
        std::cout << values[index];
    }
    std::cout << ']';
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(nullptr, nullptr);
    try
    {
        rkrobot::StreamOptions options;
        options.direction = rkrobot::StreamDirection::Pull;
        int expected = 0;
        int marker_interval_ms = 2000;
        auto timing = rkrobot::SrtTiming::RecoverFromPcr;
        std::string ready_file;
        for (int index = 1; index < argc; ++index)
        {
            const std::string argument = argv[index];
            if (argument == "--k7")
            {
                options.capture.input = rkrobot::RecordingInput::K7Imx415;
            }
            else if ((argument == "--uri" || argument == "--expect-ms" || argument == "--ready-file"
                      || argument == "--srt-timing" || argument == "--marker-interval-ms")
                     && index + 1 < argc)
            {
                const std::string value = argv[++index];
                if (argument == "--uri")
                {
                    options.endpoint = value;
                }
                else if (argument == "--srt-timing")
                {
                    if (value != "pcr" && value != "pts")
                    {
                        throw std::runtime_error("SRT timing must be pcr or pts");
                    }
                    timing = value == "pts" ? rkrobot::SrtTiming::PreservePts
                                            : rkrobot::SrtTiming::RecoverFromPcr;
                }
                else if (argument == "--ready-file")
                {
                    ready_file = value;
                }
                else
                {
                    std::size_t consumed = 0;
                    const int number = std::stoi(value, &consumed);
                    if (consumed != value.size())
                    {
                        throw std::runtime_error("Expected an integer");
                    }
                    if (argument == "--marker-interval-ms")
                    {
                        if (number < 2000 || number > 60000)
                        {
                            throw std::runtime_error("Marker interval must be 2000..60000 ms");
                        }
                        marker_interval_ms = number;
                    }
                    else
                    {
                        if (number < -500 || number > 500)
                        {
                            throw std::runtime_error("Expected offset must be within +/-500 ms");
                        }
                        expected = number;
                    }
                }
            }
            else
            {
                throw std::runtime_error("Unknown or incomplete argument");
            }
        }
        auto source = std::make_shared<rkrobot::SharedVideoSource>(options, timing);
        rkrobot::GstAvSyncSnapshot measured;
        rkrobot::SharedVideoSnapshot input;
        {
            rkrobot::GstAvSyncMeasurement observation;
            rkrobot::GstSharedConsumer consumer;
            observation.attach(consumer.get());
            consumer.start(source);
            if (!ready_file.empty())
            {
                std::ofstream ready(ready_file);
                ready << "ready\n";
                ready.close();
                if (!ready)
                {
                    throw std::runtime_error("Cannot publish consumer readiness");
                }
            }
            using Clock = std::chrono::steady_clock;
            const auto deadline =
                Clock::now() + std::chrono::milliseconds(2 * marker_interval_ms + 8000);
            auto complete = deadline;
            while (Clock::now() < deadline)
            {
                source->check();
                consumer.check();
                measured = observation.snapshot(expected, 40, marker_interval_ms);
                if (measured.content.video_markers_ms.size() == 3
                    && measured.content.audio_markers_ms.size() == 3)
                {
                    if (complete == deadline)
                    {
                        complete = Clock::now() + std::chrono::milliseconds(400);
                    }
                    if (Clock::now() >= complete)
                    {
                        break;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            source->quiesce_network();
            consumer.stop();
            measured = observation.snapshot(expected, 40, marker_interval_ms);
            input = source->snapshot();
        }
        const auto released = source->snapshot();
        if (released.subscribers || released.audio_subscribers || input.delivery_errors
            || !source->close())
        {
            throw std::runtime_error("Shared input did not release cleanly");
        }
        const auto& content = measured.content;
        std::cout << "{\"scope\":\"network decode and shared consumer; excludes physical outputs\","
                  << "\"srt_timing\":\""
                  << (timing == rkrobot::SrtTiming::PreservePts ? "pts" : "pcr")
                  << "\",\"decoder\":\"" << input.decoder << "\",\"expected_ms\":" << expected
                  << ",\"video_frames\":" << measured.video_frames
                  << ",\"audio_buffers\":" << measured.audio_buffers
                  << ",\"marker_interval_ms\":" << marker_interval_ms
                  << ",\"timestamp_guard\":" << (input.timestamp_guard_enabled ? "true" : "false")
                  << ",\"timestamp_fault\":\"" << input.timestamp_fault << "\""
                  << ",\"timestamp_rejected\":" << input.timestamp_rejected
                  << ",\"audio_overlap_buffers\":" << measured.audio_overlap_buffers
                  << ",\"maximum_audio_overlap_ms\":" << measured.maximum_audio_overlap_ms
                  << ",\"video_markers_ms\":";
        print_array(content.video_markers_ms);
        std::cout << ",\"audio_markers_ms\":";
        print_array(content.audio_markers_ms);
        std::cout << ",\"audio_minus_video_ms\":";
        print_array(content.audio_minus_video_ms);
        std::cout << ",\"maximum_error_ms\":";
        if (content.maximum_error_ms)
        {
            std::cout << *content.maximum_error_ms;
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"invalid_timestamps\":" << content.invalid_timestamps
                  << ",\"timestamp_regressions\":" << content.timestamp_regressions
                  << ",\"input_video_regressions\":" << input.timeline.video.regressions
                  << ",\"input_audio_regressions\":" << input.timeline.audio.regressions
                  << ",\"released_video_subscribers\":" << released.subscribers
                  << ",\"released_audio_subscribers\":" << released.audio_subscribers
                  << ",\"tolerance_ms\":40,\"passed\":" << (content.passed ? "true" : "false")
                  << "}\n";
        return content.passed ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
