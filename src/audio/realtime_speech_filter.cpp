#include "realtime_speech_filter.hpp"
#include <algorithm>
#include <stdexcept>

namespace rkrobot
{
RealtimeSpeechFilter::RealtimeSpeechFilter(SpeechInputProfile profile)
    : profile_(profile)
{
    reset();
}

void RealtimeSpeechFilter::reset()
{
    const int suppression_db = profile_ == SpeechInputProfile::k7_live ? -18 :
        profile_ == SpeechInputProfile::k7_analog ? -24 : -12;
    auto replacement = std::make_unique<SpeechDenoiser>(1, suppression_db, profile_);
    denoiser_ = std::move(replacement);
    pending_ = {};
    filled_ = 0;
    input_ = output_ = 0;
    primed_ = finished_ = failed_ = false;
}

bool RealtimeSpeechFilter::process_frame(const Emit& emit)
{
    std::array<std::int16_t, SpeechDenoiser::frame_samples> reference{};
    const bool active = playback && input_ >= pending_.size()
        && playback(input_ - pending_.size(), reference.data());
    denoiser_->process(pending_.data(), pending_.size(), active ? reference.data() : nullptr);
    filled_ = 0;
    if (!primed_)
    {
        primed_ = true;
        return true;
    }
    const auto count =
        static_cast<std::size_t>(std::min<std::uint64_t>(pending_.size(), input_ - output_));
    if (count && !emit(pending_.data(), count, output_))
    {
        failed_ = true;
        return false;
    }
    output_ += count;
    return true;
}

bool RealtimeSpeechFilter::push(const std::int16_t* samples, std::size_t count, const Emit& emit)
{
    if (finished_ || failed_ || (!samples && count) || !emit)
    {
        throw std::logic_error("invalid speech filter input or lifecycle");
    }
    while (count)
    {
        const auto copied = std::min(count, pending_.size() - filled_);
        std::copy_n(samples, copied, pending_.data() + filled_);
        samples += copied;
        count -= copied;
        filled_ += copied;
        input_ += copied;
        if (filled_ == pending_.size() && !process_frame(emit))
        {
            return false;
        }
    }
    return true;
}

bool RealtimeSpeechFilter::finish(const Emit& emit)
{
    if (failed_ || !emit)
    {
        throw std::logic_error("invalid speech filter drain");
    }
    if (finished_)
    {
        return true;
    }
    if (filled_)
    {
        std::fill(pending_.begin() + filled_, pending_.end(), 0);
        if (!process_frame(emit))
        {
            return false;
        }
    }
    if (output_ < input_)
    {
        pending_.fill(0);
        if (!process_frame(emit))
        {
            return false;
        }
    }
    finished_ = true;
    return true;
}

std::uint64_t RealtimeSpeechFilter::input_samples() const noexcept
{
    return input_;
}

std::uint64_t RealtimeSpeechFilter::output_samples() const noexcept
{
    return output_;
}
} // namespace rkrobot
