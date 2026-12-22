#include "speech_denoiser.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}
} // namespace

int main()
{
    try
    {
        rkrobot::SpeechDenoiser stereo(2);
        rkrobot::SpeechDenoiser mono(1);
        std::vector<std::int16_t> input(960), reference(480);
        for (unsigned frame = 0; frame < 200; ++frame)
        {
            for (unsigned i = 0; i < 480; ++i)
            {
                reference[i] = static_cast<std::int16_t>(
                    static_cast<int>((i * 17 + frame * 31) % 4000) - 2000);
                input[2 * i] = reference[i];
                input[2 * i + 1] = 0;
            }
            stereo.process(input.data(), input.size());
            mono.process(reference.data(), reference.size());
            for (unsigned i = 0; i < 480; ++i)
            {
                require(input[2 * i] == reference[i], "channel state differs from mono");
                require(input[2 * i + 1] == 0, "silent channel contains crosstalk");
            }
        }
        rkrobot::SpeechDenoiser live(1, -18, rkrobot::SpeechInputProfile::k7_live);
        int peak = 0;
        for (int frame = 0; frame < 20; ++frame)
        {
            for (int i = 0; i < 480; ++i)
                reference[i] = static_cast<std::int16_t>(30000 * std::sin(i * 0.13));
            live.process(reference.data(), reference.size());
            for (const auto value : reference)
                peak = std::max(peak, std::abs(static_cast<int>(value)));
        }
        require(peak > 22000 && peak < 32000, "live limiter muted or clipped loud input");
        bool rejected = false;
        try
        {
            stereo.process(input.data(), 959);
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected, "partial frame accepted");
        rejected = false;
        try
        {
            rkrobot::SpeechDenoiser invalid(0);
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected, "invalid channels accepted");
        std::cout << "speech denoiser contract passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
