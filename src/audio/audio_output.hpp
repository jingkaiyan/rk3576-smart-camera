#pragma once
#include <string>

namespace rkrobot
{
enum class AudioBackend
{
    PulseAudio,
    Alsa,
};

struct AudioOutputConfig
{
    AudioBackend backend{AudioBackend::PulseAudio};
    std::string device{"default"};

    const char* factory() const;
    // Includes conversion, 48 kHz stereo caps and software volume before the sink.
    std::string graph(const char* sink_name, const char* client_name) const;
};

// Explicit deployment selection; Ubuntu keeps PulseAudio unless configured otherwise.
AudioOutputConfig audio_output_config();
} // namespace rkrobot
