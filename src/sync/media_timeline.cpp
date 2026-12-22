#include "media_timeline.hpp"
#include <cmath>

namespace rkrobot
{
void MediaTimeline::Track::reset_window() noexcept
{
    count = 0;
    mean_x = mean_y = variance_x = covariance = 0;
}

void MediaTimeline::Track::observe(std::optional<std::int64_t> pts,
                                   std::int64_t observed,
                                   bool discontinuity) noexcept
{
    ++counters.samples;
    if (discontinuity)
    {
        ++counters.discontinuities;
        previous_pts.reset();
        reset_window();
    }
    if (!pts || *pts < 0 || observed < 0)
    {
        ++counters.invalid_pts;
        counters.latest_pts_ns.reset();
        counters.latest_observed_ns.reset();
        return;
    }
    if (previous_pts && *pts < *previous_pts)
    {
        ++counters.regressions;
        reset_window();
    }
    // A caller clock reset must not contaminate a rate estimate either.
    if (counters.latest_observed_ns && observed < *counters.latest_observed_ns)
    {
        reset_window();
    }
    previous_pts = pts;
    counters.latest_pts_ns = pts;
    counters.latest_observed_ns = observed;
    if (count == 0)
    {
        origin_pts = *pts;
        origin_observed = observed;
    }
    const double x = static_cast<double>(observed - origin_observed) / 1e9;
    const double y = static_cast<double>(*pts - origin_pts) / 1e9;
    ++count;
    // Online covariance avoids accumulating large absolute clock timestamps.
    const double dx = x - mean_x;
    mean_x += dx / static_cast<double>(count);
    mean_y += (y - mean_y) / static_cast<double>(count);
    variance_x += dx * (x - mean_x);
    covariance += dx * (y - mean_y);
}

TimelineTrackSnapshot MediaTimeline::Track::snapshot() const noexcept
{
    auto result = counters;
    result.window_samples = count;
    if (count && counters.latest_observed_ns)
    {
        result.window_ms =
            static_cast<double>(*counters.latest_observed_ns - origin_observed) / 1e6;
        if (count >= 16 && result.window_ms >= 10000 && variance_x > 0)
        {
            const double ppm = (covariance / variance_x - 1.0) * 1e6;
            if (std::isfinite(ppm))
            {
                result.rate_error_ppm = ppm;
            }
        }
    }
    return result;
}

void MediaTimeline::observe(bool audio,
                            std::optional<std::int64_t> running_pts_ns,
                            std::int64_t observed_ns,
                            bool discontinuity) noexcept
{
    (audio ? audio_ : video_).observe(running_pts_ns, observed_ns, discontinuity);
}

MediaTimelineSnapshot MediaTimeline::snapshot() const noexcept
{
    MediaTimelineSnapshot result{video_.snapshot(), audio_.snapshot(), std::nullopt};
    const auto& video = result.video;
    const auto& audio = result.audio;
    if (video.latest_pts_ns && audio.latest_pts_ns && video.latest_observed_ns
        && audio.latest_observed_ns)
    {
        const double arrival_delta =
            static_cast<double>(*video.latest_observed_ns - *audio.latest_observed_ns);
        // Do not compare one live track against the other's stale timestamp.
        if (std::abs(arrival_delta) <= 250e6)
        {
            const double pts_delta =
                static_cast<double>(*video.latest_pts_ns - *audio.latest_pts_ns);
            result.relative_offset_ms = (pts_delta - arrival_delta) / 1e6;
        }
    }
    return result;
}
} // namespace rkrobot
