#pragma once
#include "speech_vad.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace rkrobot
{
struct SpeechClip
{
    std::uint64_t start_sample{0};
    std::uint64_t origin_ns{0};
    std::vector<std::int16_t> pcm;
};

struct SpeechSnapshot
{
    bool enabled{false}, active{false}, eos{false}, clip_ready{false};
    std::uint64_t samples{0}, frames{0}, voice_frames{0};
    std::uint64_t starts{0}, clips{0}, dropped_clips{0}, discontinuities{0}, errors{0};
    std::uint64_t last_start_sample{0}, last_end_sample{0}, last_clip_samples{0};
};

// Single processing thread. Owns actual pre-roll PCM and at most one completed clip.
class SpeechClipBuffer
{
  public:
    SpeechClipBuffer();
    ~SpeechClipBuffer();
    void frame(const std::int16_t*, std::size_t, const std::optional<SpeechBoundary>&);
    void finish(const std::optional<SpeechBoundary>&);
    std::optional<SpeechClip> take();
    SpeechSnapshot snapshot() const;
    void reset();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Timestamp discontinuities discard incomplete and queued clips; audio never leaves this object
// through the control protocol. take_clip() transfers PCM ownership to an in-process consumer.
class SpeechCapture
{
  public:
    SpeechCapture();
    ~SpeechCapture();
    void push(const std::int16_t*, std::size_t, std::uint64_t pts_ns, bool discontinuity);
    void finish();
    void abort();
    void restart(); // Discard VAD/pre-roll/queued clips without altering the media audio branch.
    void error();
    SpeechSnapshot snapshot() const;
    std::optional<SpeechClip> take_clip();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
