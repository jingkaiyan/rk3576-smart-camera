#pragma once
#include <cstdint>
#include <optional>

namespace rkrobot
{
struct TimelineTrackSnapshot
{
    std::uint64_t samples{}, invalid_pts{}, regressions{}, discontinuities{};
    std::uint64_t window_samples{};
    double window_ms{};
    std::optional<double> rate_error_ppm;
    std::optional<std::int64_t> latest_pts_ns, latest_observed_ns;
};

struct MediaTimelineSnapshot
{
    TimelineTrackSnapshot video, audio;
    std::optional<double> relative_offset_ms;
};

// Decoded input telemetry, not acoustic/optical synchronization measurement.
// The caller serializes observe/snapshot. Each track uses constant storage.
class MediaTimeline
{
  public:
    void observe(bool audio,
                 std::optional<std::int64_t> running_pts_ns,
                 std::int64_t observed_ns,
                 bool discontinuity) noexcept;
    MediaTimelineSnapshot snapshot() const noexcept;

  private:
    struct Track
    {
        TimelineTrackSnapshot counters;
        std::optional<std::int64_t> previous_pts;
        std::int64_t origin_pts{}, origin_observed{};
        std::uint64_t count{};
        double mean_x{}, mean_y{}, variance_x{}, covariance{};

        void reset_window() noexcept;
        void observe(std::optional<std::int64_t> pts,
                     std::int64_t observed,
                     bool discontinuity) noexcept;
        TimelineTrackSnapshot snapshot() const noexcept;
    };

    Track video_, audio_;
};
} // namespace rkrobot
