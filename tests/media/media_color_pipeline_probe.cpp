#include "gst_mpp_backend.hpp"
#include "media_recorder.hpp"
#include "media_stream.hpp"
#include "shared_audio_source.hpp"
#include "shared_video_source.hpp"
#include <gst/gst.h>
#include <gst/video/video.h>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
rkrobot::Event wait_completed(rkrobot::IMediaPort& port, const rkrobot::Operation& operation)
{
    const auto deadline = rkrobot::Clock::now() + std::chrono::seconds(12);
    while (rkrobot::Clock::now() < deadline)
    {
        for (const auto& event : port.poll())
        {
            if (!(event.operation == operation))
            {
                throw std::runtime_error("Unexpected operation in colour validation");
            }
            if (event.kind == rkrobot::EventKind::Completed)
            {
                return event;
            }
            if (event.kind == rkrobot::EventKind::Started)
            {
                std::cout << "started=true" << std::endl;
            }
            if (event.kind == rkrobot::EventKind::Failed
                || event.kind == rkrobot::EventKind::Stopped)
            {
                throw std::runtime_error("Media colour task failed: " + event.detail);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    port.cancel(operation);
    throw std::runtime_error("Media colour validation deadline expired");
}

void verify_pull(const std::string& endpoint)
{
    rkrobot::StreamOptions options;
    options.direction = rkrobot::StreamDirection::Pull;
    options.endpoint = endpoint;
    options.capture.input = rkrobot::RecordingInput::K7Imx415;
    rkrobot::SharedVideoSource source(options);
    const auto deadline = rkrobot::Clock::now() + std::chrono::seconds(12);
    while (rkrobot::Clock::now() < deadline)
    {
        try
        {
            source.check();
        }
        catch (const std::exception&)
        {
            if (source.snapshot().frames < 30)
            {
                throw;
            }
            break; // The bounded publisher disconnects after its test task.
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto state = source.snapshot();
    std::cout << "decoded_frames=" << state.frames << '\n'
              << "decoder=" << state.decoder << '\n'
              << "raw_caps=" << state.raw_caps << std::endl;
    auto* caps = gst_caps_from_string(state.raw_caps.c_str());
    GstVideoInfo info{};
    const bool valid = caps && gst_video_info_from_caps(&info, caps)
                       && info.colorimetry.range == GST_VIDEO_COLOR_RANGE_0_255
                       && info.colorimetry.matrix == GST_VIDEO_COLOR_MATRIX_BT709;
    if (caps)
    {
        gst_caps_unref(caps);
    }
    if (!valid || state.frames < 30 || state.decoder != "mppvideodec")
    {
        throw std::runtime_error("Shared network decoder did not preserve full-range BT.709");
    }
    if (!source.close())
    {
        throw std::runtime_error("Shared network source did not close");
    }
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if ((argc != 3 && argc != 4)
            || (std::string(argv[1]) != "record" && std::string(argv[1]) != "publish"
                && std::string(argv[1]) != "pull"))
        {
            throw std::invalid_argument(
                "Usage: media_color_pipeline_probe record DIRECTORY | publish URL | pull URL; "
                "camera/synthetic silence for publish, never MIC");
        }
        gst_init(nullptr, nullptr);
        rkrobot::ensure_mpp_color_backend();
        std::cout << "backend=" << rkrobot::mpp_color_backend_path() << std::endl;
        if (std::string(argv[1]) == "pull")
        {
            verify_pull(argv[2]);
            std::cout << "completed=true\n";
            return 0;
        }
        rkrobot::CaptureSettings capture;
        capture.input = rkrobot::RecordingInput::K7Imx415;
        const std::string profile_name = argc == 4 ? argv[3] : "720p";
        capture.video_bitrate_bps = 0; // Resolve from the shared camera profile.
        capture.video_gop = 30;
        capture.shared_video = std::make_shared<rkrobot::SharedVideoSource>(true, profile_name);
        capture.shared_audio =
            std::make_shared<rkrobot::SharedAudioSource>(false, false);
        const rkrobot::Operation operation{"colour-pipeline-check", 1, 1};
        rkrobot::Spec spec;
        spec.duration_ms = 6000;
        if (std::string(argv[1]) == "record")
        {
            rkrobot::RecorderOptions options;
            options.capture = capture;
            rkrobot::GstRecorder recorder(argv[2], options);
            if (!recorder.start(operation, spec))
            {
                throw std::runtime_error("Recording start rejected");
            }
            const auto event = wait_completed(recorder, operation);
            const auto state = recorder.snapshot();
            if (!event.committed || event.artifact.empty() || state.encoded_video_buffers < 30
                || state.timestamp_errors)
            {
                throw std::runtime_error("Recording did not commit enough valid frames");
            }
            std::cout << "artifact=" << event.artifact << '\n'
                      << "video_buffers=" << state.encoded_video_buffers << '\n';
        }
        else
        {
            rkrobot::StreamOptions options;
            options.capture = capture;
            options.endpoint = argv[2];
            rkrobot::GstStream stream(options);
            if (!stream.start(operation, spec))
            {
                throw std::runtime_error("Publish start rejected");
            }
            wait_completed(stream, operation);
            const auto state = stream.snapshot();
            if (state.video_buffers < 30 || state.timestamp_errors)
            {
                throw std::runtime_error("Publish did not deliver enough valid frames");
            }
            std::cout << "video_buffers=" << state.video_buffers << '\n'
                      << "video_caps=" << state.video_caps << '\n';
        }
        std::cout << "completed=true\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
