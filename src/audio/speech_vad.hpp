#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

namespace rkrobot
{
// One detector per mono 48kHz stream. Not shared across processing threads.
class VoiceActivityDetector
{
  public:
    explicit VoiceActivityDetector(int mode = 2);
    ~VoiceActivityDetector();
    VoiceActivityDetector(const VoiceActivityDetector&) = delete;
    VoiceActivityDetector& operator=(const VoiceActivityDetector&) = delete;
    bool process(const std::int16_t* samples, std::size_t count);
    void reset();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct SpeechBoundary
{
    enum class Kind
    {
        Start,
        End
    };
    enum class Reason
    {
        Voice,
        Silence,
        Limit,
        Eos
    };
    Kind kind;
    Reason reason;
    std::uint64_t sample;
    std::uint64_t observed_at;
};

// Debounces frame decisions; does not discard audio or change its timestamps.
class SpeechSegmenter
{
  public:
    std::optional<SpeechBoundary> advance(bool speech, std::size_t valid_samples = 480);
    std::optional<SpeechBoundary> finish();
    void reset();
    std::uint64_t samples() const noexcept;

  private:
    std::uint64_t position_{0};
    std::uint64_t candidate_{0};
    std::uint64_t start_{0};
    std::uint64_t silence_{0};
    unsigned consecutive_{0};
    bool active_{false};
    bool finished_{false};
};
} // namespace rkrobot
