#include "audio_output.hpp"
#include <cstdlib>
#include <stdexcept>

namespace rkrobot
{
namespace
{
std::string quoted(const std::string& value)
{
    std::string result{"\""};
    for (char c : value)
    {
        if (c == '\\' || c == '"')
        {
            result += '\\';
        }
        result += c;
    }
    return result + '"';
}
} // namespace

const char* AudioOutputConfig::factory() const
{
    return backend == AudioBackend::Alsa ? "alsasink" : "pulsesink";
}

std::string AudioOutputConfig::graph(const char* sink_name, const char* client_name) const
{
    std::string result =
        "audioconvert ! audioresample ! "
        "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=2 ! "
        "volume volume=0.25 ! ";
    result += std::string(factory()) + " name=" + sink_name;
    result += backend == AudioBackend::Alsa ? " device=" + quoted(device)
                                           : " client-name=" + quoted(client_name);
    return result + " sync=true provide-clock=false buffer-time=100000 latency-time=10000 ";
}

AudioOutputConfig audio_output_config()
{
    AudioOutputConfig result;
    const char* backend = std::getenv("RKROBOT_AUDIO_BACKEND");
    if (!backend || !*backend || std::string(backend) == "pulse")
    {
        return result;
    }
    if (std::string(backend) != "alsa")
    {
        throw std::invalid_argument("RKROBOT_AUDIO_BACKEND must be pulse or alsa");
    }
    result.backend = AudioBackend::Alsa;
    const char* device = std::getenv("RKROBOT_ALSA_DEVICE");
    if (device && *device)
    {
        result.device = device;
    }
    return result;
}
} // namespace rkrobot
