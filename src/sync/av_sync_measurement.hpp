#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace rkrobot
{
struct AvSyncResult
{
    std::vector<double> video_markers_ms, audio_markers_ms, audio_minus_video_ms;
    std::uint64_t invalid_timestamps{}, timestamp_regressions{};
    std::optional<double> maximum_error_ms;
    bool passed{false};
};

// Content landmarks on decoded media time. Caller serializes access.
// Audio is mono S16 at 48 kHz; detection uses non-overlapping 5 ms RMS windows.
// Call begin_audio_buffer once for each actual buffer PTS before feeding samples.
class AvSyncMeasurement
{
  public:
    void video_frame(bool bright, std::int64_t running_pts_ns);
    bool begin_audio_buffer(std::int64_t running_pts_ns);
    void audio_sample(std::int16_t sample, std::int64_t running_pts_ns);
    AvSyncResult
    result(double expected_offset_ms, double tolerance_ms, double marker_interval_ms = 2000) const;

  private:
    bool accept_timestamp(std::int64_t stamp, std::int64_t& previous);
    void add_marker(std::vector<std::int64_t>& markers, std::int64_t stamp);
    std::vector<std::int64_t> video_, audio_;
    std::int64_t previous_video_{-1}, previous_audio_{-1}, window_start_{};
    std::uint64_t invalid_{}, regressions_{};
    std::size_t window_samples_{};
    double energy_{};
    bool video_active_{false}, audio_active_{false};
};
} // namespace rkrobot
