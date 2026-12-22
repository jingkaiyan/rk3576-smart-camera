#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>

namespace rkrobot
{
enum class SpeechInputProfile
{
    standard,
    k7_live, // Mono live MIC with echo reference and automatic gain.
    k7_analog, // 100-6500 Hz conditioning and fixed gain, validated for the K7 MIC.
};

// Optional SpeexDSP runtime backend. One instance per stream, one processing thread.
// Processes exactly 10ms of 48kHz interleaved PCM16; no VAD.
class SpeechDenoiser
{
  public:
    static constexpr unsigned sample_rate = 48000;
    static constexpr std::size_t frame_samples = 480;
    explicit SpeechDenoiser(unsigned channels,
                            int suppression_db = -12,
                            SpeechInputProfile profile = SpeechInputProfile::standard);
    ~SpeechDenoiser();
    SpeechDenoiser(const SpeechDenoiser&) = delete;
    SpeechDenoiser& operator=(const SpeechDenoiser&) = delete;
    // Reference, when supplied, is one aligned 480-sample mono speaker frame.
    void process(std::int16_t* interleaved, std::size_t sample_count,
                 const std::int16_t* reference = nullptr);
    double gain() const;
    double echo_reduction_db() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
