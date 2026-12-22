#include "speech_capture.hpp"
#include <algorithm>
#include <array>
#include <mutex>
#include <stdexcept>

namespace rkrobot
{
namespace
{
constexpr std::size_t frame_size = 480;
constexpr std::size_t history_size = 9600 + 3 * frame_size;
constexpr std::size_t maximum_clip = 720000 + frame_size;
constexpr std::uint64_t second = 1000000000;

std::uint64_t sample_time(std::uint64_t samples)
{
    return samples / 48000 * second + samples % 48000 * second / 48000;
}
} // namespace

struct SpeechClipBuffer::Impl
{
    std::array<std::int16_t, history_size> history{};
    std::vector<std::int16_t> active;
    std::optional<SpeechClip> ready;
    SpeechSnapshot state;

    Impl()
    {
        active.reserve(maximum_clip);
        state.enabled = true;
    }

    void close(const SpeechBoundary& boundary)
    {
        if (!state.active || boundary.kind != SpeechBoundary::Kind::End
            || boundary.sample != state.samples)
        {
            throw std::logic_error("invalid speech clip end");
        }
        if (ready)
        {
            ++state.dropped_clips;
        }
        ready = SpeechClip{state.last_start_sample, 0, std::move(active)};
        active = {};
        active.reserve(maximum_clip);
        state.active = false;
        state.clip_ready = true;
        state.last_end_sample = boundary.sample;
        state.last_clip_samples = ready->pcm.size();
        ++state.clips;
    }
};

SpeechClipBuffer::SpeechClipBuffer()
    : impl_(std::make_unique<Impl>())
{
}

SpeechClipBuffer::~SpeechClipBuffer() = default;

void SpeechClipBuffer::frame(const std::int16_t* pcm,
                             std::size_t count,
                             const std::optional<SpeechBoundary>& boundary)
{
    auto& s = *impl_;
    if (!pcm || count == 0 || count > frame_size || s.state.eos)
    {
        throw std::logic_error("invalid speech clip frame");
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        s.history[(s.state.samples + i) % history_size] = pcm[i];
    }
    s.state.samples += count;
    if (s.state.active)
    {
        if (s.active.size() + count > maximum_clip)
        {
            throw std::logic_error("speech clip capacity exceeded");
        }
        s.active.insert(s.active.end(), pcm, pcm + count);
    }
    if (!boundary)
    {
        return;
    }
    if (boundary->kind == SpeechBoundary::Kind::End)
    {
        s.close(*boundary);
        return;
    }
    if (s.state.active || boundary->sample > s.state.samples
        || s.state.samples - boundary->sample > history_size)
    {
        throw std::logic_error("speech pre-roll is outside retained history");
    }
    s.active.clear();
    for (auto i = boundary->sample; i < s.state.samples; ++i)
    {
        s.active.push_back(s.history[i % history_size]);
    }
    s.state.last_start_sample = boundary->sample;
    s.state.active = true;
    ++s.state.starts;
}

void SpeechClipBuffer::finish(const std::optional<SpeechBoundary>& boundary)
{
    if (boundary)
    {
        impl_->close(*boundary);
    }
    impl_->state.eos = true;
}

std::optional<SpeechClip> SpeechClipBuffer::take()
{
    auto result = std::move(impl_->ready);
    impl_->ready.reset();
    impl_->state.clip_ready = false;
    return result;
}

SpeechSnapshot SpeechClipBuffer::snapshot() const
{
    return impl_->state;
}

void SpeechClipBuffer::reset()
{
    impl_->history.fill(0);
    impl_->active.clear();
    impl_->ready.reset();
    impl_->state = {};
    impl_->state.enabled = true;
}

struct SpeechCapture::Impl
{
    mutable std::mutex mutex;
    VoiceActivityDetector detector;
    SpeechSegmenter segmenter;
    SpeechClipBuffer clips;
    std::array<std::int16_t, frame_size> pending{};
    std::size_t filled{0};
    std::uint64_t origin{0}, received{0}, frames{0}, voice_frames{0};
    std::uint64_t gaps{0}, errors{0};
    bool has_origin{false}, ended{false}, failed{false};

    void reset_segment()
    {
        detector.reset();
        segmenter.reset();
        clips.reset();
        filled = 0;
        received = frames = voice_frames = 0;
        has_origin = false;
    }

    void process(std::size_t count)
    {
        const bool voice = detector.process(pending.data(), count);
        ++frames;
        voice_frames += voice;
        clips.frame(pending.data(), count, segmenter.advance(voice, count));
        filled = 0;
    }
};

SpeechCapture::SpeechCapture()
    : impl_(std::make_unique<Impl>())
{
}

SpeechCapture::~SpeechCapture() = default;

void SpeechCapture::push(const std::int16_t* pcm,
                         std::size_t count,
                         std::uint64_t pts,
                         bool discontinuity)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto& s = *impl_;
    if (s.ended || s.failed)
    {
        return;
    }
    if (!pcm || count > 48000)
    {
        throw std::invalid_argument("invalid speech branch PCM");
    }
    if (s.has_origin)
    {
        const auto expected = s.origin + sample_time(s.received);
        const auto gap = expected > pts ? expected - pts : pts - expected;
        if (discontinuity || gap > 2000000)
        {
            ++s.gaps;
            s.reset_segment();
        }
    }
    if (!s.has_origin)
    {
        s.origin = pts;
        s.has_origin = true;
    }
    s.received += count;
    while (count)
    {
        const auto copied = std::min(count, frame_size - s.filled);
        std::copy_n(pcm, copied, s.pending.data() + s.filled);
        s.filled += copied;
        count -= copied;
        pcm += copied;
        if (s.filled == frame_size)
        {
            s.process(frame_size);
        }
    }
}

void SpeechCapture::finish()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto& s = *impl_;
    if (s.ended || s.failed)
    {
        return;
    }
    if (s.filled)
    {
        s.process(s.filled);
    }
    s.clips.finish(s.segmenter.finish());
    s.ended = true;
}

void SpeechCapture::abort()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->ended)
    {
        impl_->reset_segment();
        impl_->ended = true;
    }
}

void SpeechCapture::error()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    ++impl_->errors;
    impl_->failed = true;
    impl_->reset_segment();
}

SpeechSnapshot SpeechCapture::snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto state = impl_->clips.snapshot();
    state.frames = impl_->frames;
    state.voice_frames = impl_->voice_frames;
    state.discontinuities = impl_->gaps;
    state.errors = impl_->errors;
    return state;
}

std::optional<SpeechClip> SpeechCapture::take_clip()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto clip = impl_->clips.take();
    if (clip)
    {
        clip->origin_ns = impl_->origin;
    }
    return clip;
}
} // namespace rkrobot

namespace rkrobot
{
void SpeechCapture::restart()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->failed)
    {
        throw std::runtime_error("cannot restart failed speech capture");
    }
    impl_->reset_segment();
    impl_->ended = false;
}
} // namespace rkrobot
