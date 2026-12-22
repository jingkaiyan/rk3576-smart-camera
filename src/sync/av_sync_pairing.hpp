#pragma once
#include <cstdint>
#include <string>
#include <optional>
#include <vector>

namespace rkrobot
{
// Each interval bounds the same physical event on the decoded media timeline.
// Video normally spans the last separated frame and the first contact frame.
struct AvEventInterval
{
    std::int64_t earliest_ns{}, latest_ns{};
};

struct AvEventPair
{
    AvEventInterval video, audio;
};

struct AvOffsetInterval
{
    double earliest_ms{}, latest_ms{};
};

struct AvPairedResult
{
    std::vector<AvOffsetInterval> audio_minus_video;
    std::optional<double> median_offset_ms, maximum_error_ms, spread_ms;
    bool measured{false}, passed{false};
    std::string reason;
};

// Events are explicitly paired by review, never inferred from a periodic cadence.
// Passing requires the entire uncertainty interval of every pair inside tolerance.
// Positive audio-minus-video means the sound is late. No timestamp is retimed here.
AvPairedResult measure_av_event_pairs(const std::vector<AvEventPair>& pairs,
                                      double expected_offset_ms = 0,
                                      double tolerance_ms = 50);
} // namespace rkrobot
