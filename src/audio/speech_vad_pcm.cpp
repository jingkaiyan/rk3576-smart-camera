#include "realtime_speech_filter.hpp"
#include "speech_vad.hpp"
#include <array>
#include <ctime>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

namespace
{
void emit(const std::optional<rkrobot::SpeechBoundary>& boundary)
{
    if (!boundary)
    {
        return;
    }
    using Boundary = rkrobot::SpeechBoundary;
    const char* reason = "voice";
    switch (boundary->reason)
    {
    case Boundary::Reason::Silence:
        reason = "silence";
        break;
    case Boundary::Reason::Limit:
        reason = "limit";
        break;
    case Boundary::Reason::Eos:
        reason = "eos";
        break;
    case Boundary::Reason::Voice:
        break;
    }
    std::cout << "{\"event\":\""
              << (boundary->kind == Boundary::Kind::Start ? "speech_start" : "speech_end")
              << "\",\"reason\":\"" << reason << "\",\"sample\":" << boundary->sample
              << ",\"observed_at_sample\":" << boundary->observed_at << ",\"sample_rate\":48000}"
              << std::endl;
}
} // namespace

int main(int argc, char** argv)
{
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    try
    {
        bool denoise = false;
        int mode = 2;
        for (int i = 1; i < argc; ++i)
        {
            const std::string argument(argv[i]);
            if (argument == "--denoise" && !denoise)
            {
                denoise = true;
            }
            else if (argument == "--mode" && i + 1 < argc && std::string(argv[i + 1]).size() == 1
                     && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '3')
            {
                mode = argv[++i][0] - '0';
            }
            else
            {
                throw std::invalid_argument(
                    "usage: speech_vad_pcm [--denoise] [--mode 0..3] < mono-48k.s16le");
            }
        }
        const auto began = std::clock();
        rkrobot::VoiceActivityDetector detector(mode);
        rkrobot::SpeechSegmenter segmenter;
        std::unique_ptr<rkrobot::RealtimeSpeechFilter> filter;
        if (denoise)
        {
            filter = std::make_unique<rkrobot::RealtimeSpeechFilter>();
        }
        std::uint64_t frames = 0, voice_frames = 0;
        const auto consume = [&](const std::int16_t* samples, std::size_t count, std::uint64_t)
        {
            const bool voice = detector.process(samples, count);
            ++frames;
            voice_frames += voice;
            emit(segmenter.advance(voice, count));
            if (!std::cout)
            {
                throw std::runtime_error("VAD event output failed");
            }
            return true;
        };
        std::array<unsigned char, 960> bytes{};
        std::array<std::int16_t, 480> samples{};
        for (;;)
        {
            std::cin.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
            const auto size = std::cin.gcount();
            if (size == 0 && std::cin.eof())
            {
                break;
            }
            if (size % 2 || std::cin.bad() || (std::cin.fail() && !std::cin.eof()))
            {
                throw std::runtime_error("invalid PCM input");
            }
            const auto count = static_cast<std::size_t>(size) / 2;
            for (std::size_t i = 0; i < count; ++i)
            {
                samples[i] = static_cast<std::int16_t>(bytes[i * 2] | (bytes[i * 2 + 1] << 8));
            }
            if (filter)
            {
                filter->push(samples.data(), count, consume);
            }
            else
            {
                consume(samples.data(), count, segmenter.samples());
            }
        }
        if (filter)
        {
            filter->finish(consume);
        }
        emit(segmenter.finish());
        const double cpu_ms = 1000.0 * (std::clock() - began) / CLOCKS_PER_SEC;
        std::cout << "{\"event\":\"summary\",\"samples\":" << segmenter.samples()
                  << ",\"frames\":" << frames << ",\"voice_frames\":" << voice_frames
                  << ",\"mode\":" << mode << ",\"denoise\":" << (denoise ? "true" : "false")
                  << ",\"cpu_ms\":" << cpu_ms << "}" << std::endl;
        if (!std::cout)
        {
            throw std::runtime_error("VAD summary output failed");
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
