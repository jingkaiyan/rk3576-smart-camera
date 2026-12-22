#pragma once
#include "speech_denoiser.hpp"
#include <array>
#include <functional>
#include <memory>

namespace rkrobot
{
// Mono 48kHz. Callback is synchronous; samples are borrowed until it returns.
// One Speex frame of algorithm delay is removed; finish() returns the retained tail.
class RealtimeSpeechFilter
{
  public:
    using Emit = std::function<bool(const std::int16_t*, std::size_t, std::uint64_t)>;
    explicit RealtimeSpeechFilter(SpeechInputProfile profile = SpeechInputProfile::standard);
    bool push(const std::int16_t* samples, std::size_t count, const Emit& emit);
    bool finish(const Emit& emit);
    void reset();
    using Reference = std::function<bool(std::uint64_t, std::int16_t*)>;
    Reference playback;
    double gain() const { return denoiser_->gain(); }
    double echo_reduction_db() const { return denoiser_->echo_reduction_db(); }
    std::uint64_t input_samples() const noexcept;
    std::uint64_t output_samples() const noexcept;

  private:
    bool process_frame(const Emit& emit);
    SpeechInputProfile profile_;
    std::unique_ptr<SpeechDenoiser> denoiser_;
    std::array<std::int16_t, SpeechDenoiser::frame_samples> pending_{};
    std::size_t filled_{0};
    std::uint64_t input_{0};
    std::uint64_t output_{0};
    bool primed_{false};
    bool finished_{false};
    bool failed_{false};
};
} // namespace rkrobot
