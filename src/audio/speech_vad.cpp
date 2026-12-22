#include "speech_vad.hpp"
#include <algorithm>
#include <array>
#include <fvad.h>
#include <stdexcept>

namespace rkrobot
{
struct VoiceActivityDetector::Impl
{
    std::unique_ptr<Fvad, decltype(&fvad_free)> state{fvad_new(), fvad_free};
    int mode;

    explicit Impl(int value)
        : mode(value)
    {
        if (!state)
        {
            throw std::runtime_error("VAD allocation failed");
        }
        configure();
    }

    void configure()
    {
        if (fvad_set_sample_rate(state.get(), 48000) != 0 || fvad_set_mode(state.get(), mode) != 0)
        {
            throw std::runtime_error("VAD configuration failed");
        }
    }
};

VoiceActivityDetector::VoiceActivityDetector(int mode)
{
    if (mode < 0 || mode > 3)
    {
        throw std::invalid_argument("VAD mode must be 0..3");
    }
    impl_ = std::make_unique<Impl>(mode);
}

VoiceActivityDetector::~VoiceActivityDetector() = default;

bool VoiceActivityDetector::process(const std::int16_t* samples, std::size_t count)
{
    if (!samples || count == 0 || count > 480)
    {
        throw std::invalid_argument("VAD requires 1..480 mono samples");
    }
    std::array<std::int16_t, 480> frame{};
    std::copy_n(samples, count, frame.data());
    const int decision = fvad_process(impl_->state.get(), frame.data(), frame.size());
    if (decision < 0)
    {
        throw std::runtime_error("VAD frame rejected");
    }
    return decision != 0;
}

void VoiceActivityDetector::reset()
{
    fvad_reset(impl_->state.get());
    impl_->configure();
}

std::optional<SpeechBoundary> SpeechSegmenter::advance(bool speech, std::size_t count)
{
    if (finished_ || count == 0 || count > 480)
    {
        throw std::logic_error("invalid VAD segment lifecycle or frame");
    }
    const auto frame_start = position_;
    position_ += count;
    if (!active_)
    {
        if (!speech)
        {
            consecutive_ = 0;
            return {};
        }
        if (consecutive_++ == 0)
        {
            candidate_ = frame_start;
        }
        if (consecutive_ < 3)
        {
            return {};
        }
        // Boundary metadata includes up to 200 ms of pre-roll.
        start_ = candidate_ > 9600 ? candidate_ - 9600 : 0;
        active_ = true;
        silence_ = 0;
        return SpeechBoundary{
            SpeechBoundary::Kind::Start, SpeechBoundary::Reason::Voice, start_, position_};
    }
    silence_ = speech ? 0 : silence_ + count;
    const bool limit = position_ - start_ >= 720000;
    if (silence_ < 19200 && !limit)
    {
        return {};
    }
    active_ = false;
    consecutive_ = 0;
    return SpeechBoundary{SpeechBoundary::Kind::End,
                          limit ? SpeechBoundary::Reason::Limit : SpeechBoundary::Reason::Silence,
                          position_,
                          position_};
}

std::optional<SpeechBoundary> SpeechSegmenter::finish()
{
    if (finished_)
    {
        return {};
    }
    finished_ = true;
    if (!active_)
    {
        return {};
    }
    active_ = false;
    return SpeechBoundary{
        SpeechBoundary::Kind::End, SpeechBoundary::Reason::Eos, position_, position_};
}

void SpeechSegmenter::reset()
{
    *this = SpeechSegmenter{};
}

std::uint64_t SpeechSegmenter::samples() const noexcept
{
    return position_;
}
} // namespace rkrobot
