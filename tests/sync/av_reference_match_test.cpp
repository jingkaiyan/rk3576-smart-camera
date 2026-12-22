#include "av_reference_match.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool value, const char* reason)
{
    if (!value)
    {
        throw std::runtime_error(reason);
    }
}

rkrobot::ReferenceTrace reference()
{
    rkrobot::ReferenceTrace r;
    unsigned random = 0x12345678;
    for (int i = 0; i < 400; ++i)
    {
        rkrobot::ReferenceVideoFrame frame;
        frame.pts_ns = std::int64_t(i) * 1000000000 / 60;
        for (auto& pixel : frame.luma)
        {
            random = random * 1664525 + 1013904223;
            pixel = random >> 24;
        }
        r.video.push_back(frame);
    }
    for (int i = 0; i < 7000; ++i)
    {
        double energy = .2 + .005 * std::sin(i / 37.0);
        for (const int marker : {2000, 3500, 4700, 5400})
        {
            energy += 3 * std::exp(-std::pow((i - marker) / 6.0, 2));
        }
        r.audio.push_back({std::int64_t(i) * 1000000, energy});
    }
    return r;
}

rkrobot::ReferenceTrace recorded(const rkrobot::ReferenceTrace& r, int extra)
{
    rkrobot::ReferenceTrace t;
    for (int i = 60; i < 360; ++i)
    {
        auto frame = r.video[i];
        frame.pts_ns -= 900000000;
        t.video.push_back(frame);
    }
    for (int i = 0; i < 5200; ++i)
    {
        const int ref = i + 900 - extra;
        t.audio.push_back({std::int64_t(i) * 1000000, r.audio.at(ref).energy});
    }
    return t;
}
} // namespace

int main()
{
    try
    {
        const auto r = reference();
        const std::vector<std::int64_t> markers{
            2000000000LL, 3500000000LL, 4700000000LL, 5400000000LL};
        for (const int extra : {0, 20, 120, -120})
        {
            const auto result = rkrobot::match_av_reference(r, recorded(r, extra), markers);
            require(result.measured && result.passed == (std::abs(extra) <= 20),
                    "Injected additional A/V drift classified incorrectly");
            require(result.first_reference_frame == 60
                        && std::abs(*result.video_shift_ms + 900) < .001,
                    "Wrong video subsequence");
            for (const auto& m : result.markers)
            {
                require(std::abs(m.added_audio_minus_video_ms - extra) < 1.01,
                        "Audio event correspondence drifted");
            }
        }
        auto t = recorded(r, 0);
        for (auto& f : t.video)
        {
            f.luma.fill(128);
        }
        require(!rkrobot::match_av_reference(r, t, markers).measured,
                "Static picture fabricated a match");
        t = recorded(r, 0);
        for (auto& a : t.audio)
        {
            a.energy = 0;
        }
        require(!rkrobot::match_av_reference(r, t, markers).passed, "Silent output passed");
        t = recorded(r, 0);
        for (std::size_t i = 150; i < t.video.size(); ++i)
        {
            t.video[i].pts_ns += 16666667;
        }
        require(!rkrobot::match_av_reference(r, t, markers).passed,
                "A dropped frame was silently time-warped");
        t = recorded(r, 0);
        t.audio[40].pts_ns = t.audio[39].pts_ns;
        require(!rkrobot::match_av_reference(r, t, markers).measured,
                "Repeated audio timestamps accepted");
        std::cout << "reference content alignment contracts passed\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
