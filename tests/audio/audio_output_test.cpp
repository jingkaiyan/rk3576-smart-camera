#include "audio_output.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}
} // namespace

int main()
{
    try
    {
        unsetenv("RKROBOT_AUDIO_BACKEND");
        unsetenv("RKROBOT_ALSA_DEVICE");
        require(rkrobot::audio_output_config().backend == rkrobot::AudioBackend::PulseAudio,
                "Ubuntu default changed");
        setenv("RKROBOT_AUDIO_BACKEND", "alsa", 1);
        setenv("RKROBOT_ALSA_DEVICE", "plughw:CARD=rockchipes8388,DEV=0", 1);
        const auto config = rkrobot::audio_output_config();
        const auto graph = config.graph("speaker", "test-player");
        require(config.backend == rkrobot::AudioBackend::Alsa
                    && config.device == "plughw:CARD=rockchipes8388,DEV=0",
                "deployment device was ignored");
        require(graph.find("rate=48000,channels=2") != std::string::npos,
                "codec clock normalization missing");
        require(graph.find("volume volume=0.25 ! alsasink") != std::string::npos
                    && graph.find("client-name") == std::string::npos,
                "PulseAudio-only properties reached ALSA");
        setenv("RKROBOT_AUDIO_BACKEND", "typo", 1);
        bool rejected = false;
        try
        {
            rkrobot::audio_output_config();
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected, "invalid deployment selected a silent fallback");
        std::cout << "audio output configuration passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
