#include "media_stream.hpp"
#include <iostream>
#include <stdexcept>

void require(bool value)
{
    if (!value)
    {
        throw std::runtime_error("stream options contract failed");
    }
}

int main()
{
    try
    {
        rkrobot::StreamOptions options;
        options.endpoint = "srt://127.0.0.1:19980?mode=caller";
        rkrobot::GstStream finite(options);
        require(!finite.supports_spec({}) && finite.supports_spec({15, 24, 20000}));
        require(!finite.supports_spec({15, 24, 20001}));
        options.continuous = true;
        rkrobot::GstStream continuous(options);
        require(continuous.supports_spec({}) && !continuous.supports_spec({15, 24, 20000}));
        options.direction = rkrobot::StreamDirection::Pull;
        require(rkrobot::validate_stream_options(options) == rkrobot::StreamProtocol::Srt);
        rkrobot::GstStream continuous_pull(options);
        require(continuous_pull.supports_spec({})
                && !continuous_pull.supports_spec({15, 24, 20000}));
        rkrobot::CaptureSettings capture;
        capture.input = rkrobot::RecordingInput::K7Imx415;
        capture.video_bitrate_bps = 1000000;
        capture.video_gop = 15;
        auto graph = rkrobot::encoded_capture_graph(capture, {}, true).video;
        require(graph.find("mpph265enc bps=1000000 gop=15") != std::string::npos);
        capture.video_bitrate_bps = 1;
        bool rejected = false;
        try
        {
            rkrobot::validate_capture_settings(capture);
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected);
        std::cout << "continuous opt-in, finite compatibility and encoding bounds passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
