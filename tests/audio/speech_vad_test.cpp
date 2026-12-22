#include "speech_vad.hpp"
#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool condition)
{
    if (!condition)
    {
        throw std::runtime_error("VAD contract failed");
    }
}

void segment_tests()
{
    using B = rkrobot::SpeechBoundary;
    rkrobot::SpeechSegmenter segment;
    for (int i = 0; i < 50; ++i)
    {
        require(!segment.advance(false));
    }
    require(!segment.advance(true));
    require(!segment.advance(true));
    auto event = segment.advance(true);
    require(event && event->kind == B::Kind::Start && event->sample == 14400
            && event->observed_at == 25440);
    for (int i = 0; i < 39; ++i)
    {
        require(!segment.advance(false));
    }
    event = segment.advance(false);
    require(event && event->kind == B::Kind::End && event->reason == B::Reason::Silence);
    require(!segment.finish());
    require(!segment.finish());
    segment.reset();
    require(segment.samples() == 0);
    require(!segment.advance(true));
    require(!segment.advance(true));
    require(bool(segment.advance(true)));
    require(!segment.advance(true, 17));
    event = segment.finish();
    require(event && event->reason == B::Reason::Eos && event->sample == 1457);
    bool rejected = false;
    try
    {
        segment.advance(false);
    }
    catch (const std::logic_error&)
    {
        rejected = true;
    }
    require(rejected);
    segment.reset();
    require(!segment.advance(true));
    require(!segment.advance(false));
    require(!segment.advance(true));
    require(!segment.advance(true));
    require(bool(segment.advance(true)));
    int frames = 5;
    while (!(event = segment.advance(true)))
    {
        ++frames;
        require(frames < 1501);
    }
    require(event->reason == B::Reason::Limit && event->sample == 720000);
}

void detector_tests()
{
    std::array<std::int16_t, 480> silence{};
    for (int mode = 0; mode < 4; ++mode)
    {
        rkrobot::VoiceActivityDetector detector(mode);
        for (int frame = 0; frame < 100; ++frame)
        {
            require(!detector.process(silence.data(), silence.size()));
        }
        detector.reset();
        require(!detector.process(silence.data(), 17));
    }
    bool rejected = false;
    try
    {
        rkrobot::VoiceActivityDetector detector(4);
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    require(rejected);
}
} // namespace

int main()
{
    try
    {
        segment_tests();
        detector_tests();
        std::cout << "VAD detector and endpoint contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
