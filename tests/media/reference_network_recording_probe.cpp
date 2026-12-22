#include "media_recorder.hpp"
#include "gst_encoded_consumer_limit.hpp"
#include "media_stream.hpp"
#include "shared_video_source.hpp"
#include <chrono>
#include <gst/gst.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
using Clock = std::chrono::steady_clock;

void require(bool condition, const char* reason)
{
    if (!condition)
    {
        throw std::runtime_error(reason);
    }
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        require(argc == 4 || (argc == 5 && std::string(argv[4]) == "slow"),
                "Usage: reference_network_recording_probe URI DIRECTORY READY_FILE [slow]");
        gst_init(nullptr, nullptr);
        const bool slow_mode = argc == 5;
        bool slow_isolated = false;
        rkrobot::StreamOptions input;
        input.direction = rkrobot::StreamDirection::Pull;
        input.endpoint = argv[1];
        input.capture.input = rkrobot::RecordingInput::K7Imx415;
        rkrobot::validate_stream_options(input);
        auto source = std::make_shared<rkrobot::SharedVideoSource>(
            input, rkrobot::SrtTiming::PreservePts);
        rkrobot::RecorderOptions options;
        options.capture.input = input.capture.input;
        options.capture.shared_video = source;
        options.capture.network_audio = true;
        options.retain_failed_partials = false;
        rkrobot::RecordingSnapshot recorded;
        rkrobot::SharedVideoSnapshot before_stop, after_stop;
        {
            rkrobot::GstRecorder recorder(argv[2], options);
            const rkrobot::Operation operation{"reference-network", 1, 1};
            rkrobot::Spec spec;
            spec.duration_ms = 20000;
            require(recorder.start(operation, spec), "Reference recording start rejected");

            struct SlowConsumer
            {
                GstElement* pipeline{};

                ~SlowConsumer()
                {
                    if (pipeline)
                    {
                        gst_element_set_state(pipeline, GST_STATE_NULL);
                        gst_object_unref(pipeline);
                    }
                }
            } slow;

            if (slow_mode)
            {
                slow.pipeline = gst_parse_launch(
                    "appsrc name=camera ! appsink max-buffers=1 drop=false sync=false async=false",
                    nullptr);
                require(slow.pipeline != nullptr, "Slow raw consumer unavailable");
                source->attach(slow.pipeline, rkrobot::SharedDeliveryPolicy::Ordered);
                require(gst_element_set_state(slow.pipeline, GST_STATE_PLAYING)
                            != GST_STATE_CHANGE_FAILURE,
                        "Slow raw consumer failed to start");
            }
            std::ofstream ready(argv[3]);
            ready << "ready\n";
            ready.close();
            require(bool(ready), "Readiness signal could not be written");
            const auto deadline = Clock::now() + std::chrono::seconds(30);
            bool stopping = false, completed = false;
            while (Clock::now() < deadline)
            {
                if (slow.pipeline && !slow_isolated)
                {
                    auto* bus = gst_element_get_bus(slow.pipeline);
                    auto* error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
                    gst_object_unref(bus);
                    if (error)
                    {
                        const bool typed = rkrobot::is_raw_consumer_limit(error);
                        gst_message_unref(error);
                        require(typed, "Slow raw consumer failed without queue provenance");
                        gst_element_set_state(slow.pipeline, GST_STATE_NULL);
                        gst_object_unref(slow.pipeline);
                        slow.pipeline = nullptr;
                        slow_isolated = true;
                    }
                }
                source->check();
                const auto media = source->snapshot();
                for (const auto& event : recorder.poll())
                {
                    if (event.kind == rkrobot::EventKind::Failed)
                    {
                        const auto snapshot = source->snapshot();
                        const auto recording = recorder.snapshot();
                        std::cerr << "Queue failure: video_peak=" << snapshot.ordered_video_peak
                                  << " audio_peak=" << snapshot.ordered_audio_peak
                                  << " input_frames=" << snapshot.frames
                                  << " caps=" << snapshot.raw_caps
                                  << " encoded_video=" << recording.encoded_video_buffers
                                  << " encoded_audio=" << recording.encoded_audio_buffers << '\n';
                    }
                    require(event.kind != rkrobot::EventKind::Failed, event.detail.c_str());
                    if (event.kind == rkrobot::EventKind::Completed)
                    {
                        require(event.committed, "Reference file was not committed");
                        completed = true;
                    }
                }
                recorded = recorder.snapshot();
                if (!stopping && media.frames >= 540 && recorded.encoded_video_buffers > 400)
                {
                    require(recorder.stop(operation), "Reference recording stop rejected");
                    stopping = true;
                }
                if (completed)
                {
                    before_stop = source->snapshot();
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            require(completed && stopping, "Reference recording exceeded its deadline");
            require(recorded.timestamp_errors == 0, "Encoded timestamp regression");
            require(recorded.pcm_input_buffers > 0 && recorded.pcm_invalid_timestamps == 0,
                    "Network PCM timestamp invalid");
            require(recorded.pcm_gap_events == 0, "Network PCM was lost before coverage");
        }
        const auto deadline = Clock::now() + std::chrono::seconds(1);
        do
        {
            source->check();
            after_stop = source->snapshot();
            if (after_stop.frames >= before_stop.frames + 6
                && after_stop.audio_frames >= before_stop.audio_frames + 4)
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } while (Clock::now() < deadline);
        require(after_stop.frames >= before_stop.frames + 6
                    && after_stop.audio_frames >= before_stop.audio_frames + 4,
                "Stopping recording interrupted the shared network input");
        require(after_stop.subscribers == 0 && after_stop.audio_subscribers == 0,
                "Reference recording leaked a subscriber");
        require(after_stop.ordered_queue_overflows == (slow_mode ? 1u : 0u)
                    && (!slow_mode || slow_isolated),
                "Ordered consumer fault isolation failed");
        source->quiesce_network();
        source.reset();
        std::cout << "{\"completed\":true,\"protocol\":\"" << "srt"
                  << "\",\"artifact\":\"" << recorded.artifact
                  << "\",\"encoded_video_buffers\":" << recorded.encoded_video_buffers
                  << ",\"encoded_audio_buffers\":" << recorded.encoded_audio_buffers
                  << ",\"pcm_input_buffers\":" << recorded.pcm_input_buffers
                  << ",\"pcm_gap_events\":" << recorded.pcm_gap_events
                  << ",\"pcm_missing_samples\":" << recorded.pcm_missing_samples
                  << ",\"slow_isolated\":" << (slow_isolated ? "true" : "false")
                  << ",\"ordered_video_peak\":" << after_stop.ordered_video_peak
                  << ",\"ordered_audio_peak\":" << after_stop.ordered_audio_peak
                  << ",\"ordered_overflows\":" << after_stop.ordered_queue_overflows
                  << ",\"audio_inserted_samples\":" << recorded.audio_inserted_samples
                  << ",\"source_continued\":true,\"input\":\"network_pcm\"}\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Reference network recording: " << error.what() << '\n';
        return 1;
    }
}
