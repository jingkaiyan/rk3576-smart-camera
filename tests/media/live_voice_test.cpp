#include "speech_denoiser.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>

int main()
{
    using Frame = std::array<short, 480>;
    rkrobot::SpeechDenoiser live(1, -18, rkrobot::SpeechInputProfile::k7_live);
    Frame mic{}, ref{}, delayed{};
    std::mt19937 rng(3576);
    int peak = 0;
    double quiet = 0, loud = 0;
    for (int n = 0; n < 700; ++n)
    {
        for (int i = 0; i < 480; ++i)
        {
            double t = (n * 480 + i) / 48000.;
            double phase = 2 * 3.14159265 * 700 * t + 90 * std::sin(31 * t);
            int amplitude = n < 200 ? 750 : n < 400 ? 14000 : 0;
            mic[i] = static_cast<short>(amplitude * std::sin(phase) + int(rng() % 40) - 20);
        }
        live.process(mic.data(), mic.size());
        for (int s : mic) peak = std::max(peak, std::abs(s));
        if (n == 199) quiet = live.gain();
        if (n == 399) loud = live.gain();
    }
    std::cout << "gain quiet=" << quiet << " loud=" << loud
              << " idle=" << live.gain() << " peak=" << peak << '\n';
    if (quiet <= loud || peak >= 32000 || live.gain() > 1.2)
        throw std::runtime_error("gain or peak limit failed");

    for (int n = 0; n < 500; ++n)
    {
        mic = delayed;
        for (int i = 0; i < 480; ++i)
        {
            ref[i] = static_cast<short>(int(rng() % 24000) - 12000);
            delayed[i] = ref[i] / 4;
        }
        live.process(mic.data(), mic.size(), ref.data());
    }
    std::cout << "echo-only reduction dB=" << live.echo_reduction_db() << std::endl;
    if (live.echo_reduction_db() < 15)
        throw std::runtime_error("delayed echo not cancelled");
}
