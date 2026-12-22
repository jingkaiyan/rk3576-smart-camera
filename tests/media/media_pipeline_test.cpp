#include "media_pipeline.hpp"
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

void rejects_invalid_camera_paths()
{
    for (const auto* path :
         {"/tmp/video51", "/dev/video", "/dev/video1 ! fakesrc", "/dev/video10000"})
    {
        rkrobot::CaptureSettings settings;
        settings.input = rkrobot::RecordingInput::K7Imx415;
        settings.camera_device = path;
        bool rejected = false;
        try
        {
            rkrobot::validate_capture_settings(settings);
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected, "unsafe camera path accepted");
    }
}

void checks_input_contracts()
{
    using namespace rkrobot;
    Spec host;
    Spec device;
    device.duration_ms = 1000;
    require(accepts_recording_spec(RecordingInput::HostSynthetic, host), "host contract rejected");
    require(!accepts_recording_spec(RecordingInput::HostSynthetic, device),
            "host accepted device duration");
    require(!accepts_recording_spec(RecordingInput::K7Imx415, host), "device accepted host counts");
    require(accepts_recording_spec(RecordingInput::K7Imx415, device), "device duration rejected");
    device.video_buffers = 30;
    require(!accepts_recording_spec(RecordingInput::K7Imx415, device), "mixed spec accepted");
    device = {};
    device.duration_ms = 20001;
    require(!accepts_recording_spec(RecordingInput::K7Imx415, device),
            "unbounded capture accepted");
}

void checks_no_software_fallback()
{
    using namespace rkrobot;
    CaptureSettings settings;
    settings.input = RecordingInput::K7Imx415;
    Spec spec;
    spec.duration_ms = 1000;
    const auto graph = recording_graph(settings, spec, 10, false);
    require(graph.find("mpph265enc") != std::string::npos, "MPP encoder missing");
    require(graph.find("videotestsrc") == std::string::npos, "test camera fallback present");
    require(graph.find("audiotestsrc") == std::string::npos, "test audio fallback present");
    require(graph.find("x265enc") == std::string::npos, "software encoder fallback present");
    // Paths are assigned as GObject properties, never parsed as graph syntax.
    require(graph.find(settings.camera_device) == std::string::npos,
            "device interpolated into graph");
    bool rejected = false;
    try
    {
        recording_graph(settings, spec, 10, true);
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    require(rejected, "device fault injection accepted");
}
} // namespace

int main()
{
    try
    {
        rejects_invalid_camera_paths();
        checks_input_contracts();
        checks_no_software_fallback();
        std::cout << "Media input contracts: PASS\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
