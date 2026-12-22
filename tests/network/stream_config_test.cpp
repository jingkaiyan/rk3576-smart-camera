#include "media_stream.hpp"
#include <iostream>
#include <stdexcept>

int main()
{
    try
    {
        rkrobot::StreamOptions options;
        options.endpoint = "srt://127.0.0.1:19000?mode=listener";
        if (rkrobot::validate_stream_options(options) != rkrobot::StreamProtocol::Srt)
        {
            throw std::runtime_error("SRT protocol mismatch");
        }
        for (const auto* endpoint : {"",
                                     "file:///tmp/video",
                                     "rtmp://127.0.0.1:1935/live/camera",
                                     "rtmp:///live/test",
                                     "rtmp://user:secret@localhost/live/test",
                                     "rtmp://localhost/live/test ! fakesink",
                                     "srt://localhost:9000",
                                     "srt://localhost:9000?xmode=caller",
                                     "srt://localhost:9000?mode=rendezvous",
                                     "srt://localhost:9000?mode=caller&mode=listener"})
        {
            options.endpoint = endpoint;
            bool rejected = false;
            try
            {
                rkrobot::validate_stream_options(options);
            }
            catch (const std::invalid_argument&)
            {
                rejected = true;
            }
            if (!rejected)
            {
                throw std::runtime_error("invalid endpoint accepted");
            }
        }
        options.endpoint = "srt://127.0.0.1:19000?mode=listener";
        options.local_playback = true;
        for (const auto input :
             {rkrobot::RecordingInput::HostSynthetic, rkrobot::RecordingInput::K7Imx415})
        {
            options.capture.input = input;
            options.direction = rkrobot::StreamDirection::Publish;
            bool rejected = false;
            try
            {
                rkrobot::validate_stream_options(options);
            }
            catch (const std::invalid_argument&)
            {
                rejected = true;
            }
            if (!rejected)
            {
                throw std::runtime_error("local publish playback accepted");
            }
        }
        options.capture.input = rkrobot::RecordingInput::HostSynthetic;
        options.direction = rkrobot::StreamDirection::Pull;
        bool rejected_host = false;
        try
        {
            rkrobot::validate_stream_options(options);
        }
        catch (const std::invalid_argument&)
        {
            rejected_host = true;
        }
        if (!rejected_host)
        {
            throw std::runtime_error("host local playback accepted");
        }
        options.capture.input = rkrobot::RecordingInput::K7Imx415;
        options.direction = rkrobot::StreamDirection::Pull;
        rkrobot::validate_stream_options(options);
        std::cout << "stream configuration contract passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
