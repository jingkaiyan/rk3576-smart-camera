#include "speech_denoiser.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
    try
    {
        if ((argc != 2 && argc != 3)
            || (std::string(argv[1]) != "1" && std::string(argv[1]) != "2"))
        {
            throw std::invalid_argument(
                "usage: audio_denoise_pcm 1|2 [suppression_db|k7-analog] < input.s16le > output.s16le");
        }
        const unsigned channels = argv[1][0] - '0';
        const bool k7_mic = argc == 3 && std::string(argv[2]) == "k7-analog";
        const int suppression_db = k7_mic ? -24 : (argc == 3 ? std::stoi(argv[2]) : -12);
        const auto profile = k7_mic ? rkrobot::SpeechInputProfile::k7_analog
                                    : rkrobot::SpeechInputProfile::standard;
        rkrobot::SpeechDenoiser denoiser(channels, suppression_db, profile);
        std::vector<std::int16_t> frame(rkrobot::SpeechDenoiser::frame_samples * channels);
        const auto bytes = static_cast<std::streamsize>(frame.size() * sizeof(std::int16_t));
        std::uint64_t frames = 0;
        for (;;)
        {
            std::cin.read(reinterpret_cast<char*>(frame.data()), bytes);
            if (std::cin.gcount() == 0 && std::cin.eof())
            {
                break;
            }
            if (std::cin.gcount() != bytes)
            {
                throw std::runtime_error("partial 10ms PCM frame");
            }
            denoiser.process(frame.data(), frame.size());
            std::cout.write(reinterpret_cast<const char*>(frame.data()), bytes);
            if (!std::cout)
            {
                throw std::runtime_error("PCM output failed");
            }
            ++frames;
        }
        std::cout.flush();
        if (!std::cout)
        {
            throw std::runtime_error("PCM output flush failed");
        }
        std::cerr << "processed_frames=" << frames << '\n';
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
