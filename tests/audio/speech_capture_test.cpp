#include "speech_capture.hpp"
#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool condition)
{
    if (!condition)
    {
        throw std::runtime_error("speech capture contract failed");
    }
}

void pre_roll_and_bounded_queue()
{
    rkrobot::SpeechSegmenter segmenter;
    rkrobot::SpeechClipBuffer buffer;
    std::array<std::int16_t, 480> pcm{};
    std::uint64_t position = 0;
    const auto feed = [&](bool speech)
    {
        for (std::size_t i = 0; i < pcm.size(); ++i)
        {
            pcm[i] = static_cast<std::int16_t>((position + i) % 30000);
        }
        buffer.frame(pcm.data(), pcm.size(), segmenter.advance(speech));
        position += pcm.size();
    };
    for (int i = 0; i < 50; ++i)
    {
        feed(false);
    }
    for (int i = 0; i < 3; ++i)
    {
        feed(true);
    }
    for (int i = 0; i < 40; ++i)
    {
        feed(false);
    }
    auto clip = buffer.take();
    require(clip && clip->start_sample == 14400 && clip->pcm.size() == 30240);
    for (std::size_t i = 0; i < clip->pcm.size(); ++i)
    {
        require(clip->pcm[i] == static_cast<std::int16_t>((14400 + i) % 30000));
    }
    require(!buffer.take());
    for (int repeat = 0; repeat < 2; ++repeat)
    {
        for (int i = 0; i < 3; ++i)
        {
            feed(true);
        }
        for (int i = 0; i < 40; ++i)
        {
            feed(false);
        }
    }
    require(buffer.snapshot().clips == 3 && buffer.snapshot().dropped_clips == 1);
    require(bool(buffer.take()));
    require(!buffer.take());
    buffer.reset();
    segmenter.reset();
    position = 0;
    for (int i = 0; i < 1500; ++i)
    {
        feed(true);
    }
    clip = buffer.take();
    require(clip && clip->pcm.size() == 720000);
    buffer.finish(segmenter.finish());
    require(buffer.snapshot().eos);
}

void eos_gap_and_abort()
{
    std::array<std::int16_t, 480> pcm{};
    rkrobot::SpeechCapture capture;
    capture.push(pcm.data(), 480, 5000000000, true);
    capture.push(pcm.data(), 480, 5010000000, false);
    capture.push(pcm.data(), 43, 5020000000, false);
    capture.finish();
    capture.finish();
    require(capture.snapshot().samples == 1003 && capture.snapshot().frames == 3);
    require(capture.snapshot().eos && capture.snapshot().errors == 0);
    capture.push(pcm.data(), 480, 5030000000, false);
    require(capture.snapshot().samples == 1003);
    rkrobot::SpeechCapture gap;
    gap.push(pcm.data(), 300, 0, true);
    gap.push(pcm.data(), 43, 1000000000, false);
    gap.finish();
    require(gap.snapshot().samples == 43 && gap.snapshot().discontinuities == 1);
    rkrobot::SpeechCapture cancelled;
    cancelled.push(pcm.data(), 300, 0, true);
    cancelled.abort();
    cancelled.finish();
    require(cancelled.snapshot().samples == 0 && !cancelled.take_clip());
}
} // namespace

int main()
{
    try
    {
        pre_roll_and_bounded_queue();
        eos_gap_and_abort();
        std::cout << "speech PCM pre-roll, queue and lifecycle contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
