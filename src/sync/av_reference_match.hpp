#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rkrobot
{
constexpr std::size_t reference_luma_size = 32 * 18;

struct ReferenceVideoFrame
{
    std::int64_t pts_ns{};
    std::array<unsigned char, reference_luma_size> luma{};
};

struct ReferenceAudioPoint
{
    std::int64_t pts_ns{};
    double energy{}; // Log differential RMS, one millisecond per point.
};

struct ReferenceTrace
{
    std::vector<ReferenceVideoFrame> video;
    std::vector<ReferenceAudioPoint> audio;
};

struct ReferenceMarkerMatch
{
    double reference_ms{}, audio_shift_ms{}, added_audio_minus_video_ms{}, score{};
};

struct ReferenceMatchResult
{
    bool measured{false}, passed{false};
    std::string reason;
    std::size_t first_reference_frame{};
    std::optional<double> video_shift_ms, audio_shift_ms;
    double video_score{}, video_margin{}, luma_error{}, video_time_range_ms{}, audio_score{};
    std::vector<ReferenceMarkerMatch> markers;
};

// Compare a contiguous re-recorded subsequence without warping either media timeline.
// Frame differences identify video content; reviewed audio events are matched independently.
// Static/ambiguous video, missing events, and changed frame cadence never pass.
ReferenceMatchResult match_av_reference(const ReferenceTrace& reference,
                                        const ReferenceTrace& output,
                                        const std::vector<std::int64_t>& marker_times_ns,
                                        double added_tolerance_ms = 30);
} // namespace rkrobot
