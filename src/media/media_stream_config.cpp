#include "media_stream.hpp"
#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace rkrobot
{
namespace
{
void validate_srt_mode(const std::string& uri)
{
    const auto query_start = uri.find('?');
    unsigned modes = 0;
    std::string query = query_start == std::string::npos ? "" : uri.substr(query_start + 1);
    while (!query.empty())
    {
        const auto end = query.find('&');
        const auto item = query.substr(0, end);
        if (item.compare(0, 5, "mode=") == 0)
        {
            if (item != "mode=caller" && item != "mode=listener")
            {
                throw std::invalid_argument("unsupported SRT mode");
            }
            ++modes;
        }
        if (end == std::string::npos)
        {
            break;
        }
        query.erase(0, end + 1);
    }
    if (modes != 1)
    {
        throw std::invalid_argument("SRT endpoint requires exactly one caller or listener mode");
    }
}
} // namespace

StreamProtocol validate_stream_options(const StreamOptions& options)
{
    validate_capture_settings(options.capture);
    if (options.direction != StreamDirection::Publish && options.direction != StreamDirection::Pull)
    {
        throw std::invalid_argument("unknown stream direction");
    }
    if (options.local_playback
        && (options.direction != StreamDirection::Pull
            || options.capture.input != RecordingInput::K7Imx415))
    {
        throw std::invalid_argument("local playback requires K7 pull backend");
    }
    if ((options.capture.speech_denoise || options.capture.speech_vad)
        && options.direction != StreamDirection::Publish)
    {
        throw std::invalid_argument("speech denoising belongs to capture/publish, not pull");
    }
    const auto& uri = options.endpoint;
    if (uri.empty() || uri.size() > 1024
        || std::any_of(uri.begin(),
                       uri.end(),
                       [](unsigned char c)
                       {
                           return std::isspace(c) || c < 32;
                       }))
    {
        throw std::invalid_argument("invalid stream endpoint");
    }
    const bool srt = uri.compare(0, 6, "srt://") == 0;
    if (!srt)
    {
        throw std::invalid_argument("only explicit SRT endpoints are supported");
    }
    const auto authority = uri.substr(uri.find("://") + 3);
    const auto host = authority.substr(0, authority.find_first_of("/?"));
    if (host.empty() || host.find('@') != std::string::npos)
    {
        throw std::invalid_argument("endpoint host required; URL userinfo is unsupported");
    }
    validate_srt_mode(uri);
    return StreamProtocol::Srt;
}

std::string stream_backend_name(const StreamOptions& options)
{
    validate_stream_options(options);
    return std::string(options.capture.input == RecordingInput::K7Imx415 ? "k7_" : "host_")
           + "srt_"
           + (options.direction == StreamDirection::Publish ? "publish" : "pull")
           + (options.capture.speech_denoise ? "_denoised" : "");
}

} // namespace rkrobot
