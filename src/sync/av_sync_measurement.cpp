#include "av_sync_measurement.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace rkrobot
{
bool AvSyncMeasurement::accept_timestamp(std::int64_t stamp, std::int64_t& previous)
{
    if (stamp < 0)
    {
        ++invalid_;
        return false;
    }
    if (previous >= 0 && stamp < previous)
    {
        ++regressions_;
    }
    previous = stamp;
    return true;
}

void AvSyncMeasurement::add_marker(std::vector<std::int64_t>& markers, std::int64_t stamp)
{
    if (markers.size() == 16)
    {
        throw std::runtime_error("Too many content landmarks");
    }
    markers.push_back(stamp);
}

void AvSyncMeasurement::video_frame(bool bright, std::int64_t running_pts_ns)
{
    if (!accept_timestamp(running_pts_ns, previous_video_))
    {
        return;
    }
    if (bright && !video_active_)
    {
        add_marker(video_, running_pts_ns);
    }
    video_active_ = bright;
}

bool AvSyncMeasurement::begin_audio_buffer(std::int64_t running_pts_ns)
{
    return accept_timestamp(running_pts_ns, previous_audio_);
}

void AvSyncMeasurement::audio_sample(std::int16_t sample, std::int64_t running_pts_ns)
{
    if (running_pts_ns < 0)
    {
        return;
    }
    if (window_samples_ == 0)
    {
        window_start_ = running_pts_ns;
    }
    const double value = static_cast<double>(sample) / 32768.0;
    energy_ += value * value;
    if (++window_samples_ == 240)
    {
        const bool active = energy_ / 240.0 > 0.15 * 0.15;
        if (active && !audio_active_)
        {
            add_marker(audio_, window_start_);
        }
        audio_active_ = active;
        window_samples_ = 0;
        energy_ = 0;
    }
}

AvSyncResult AvSyncMeasurement::result(double expected_offset_ms,
                                       double tolerance_ms,
                                       double marker_interval_ms) const
{
    AvSyncResult result;
    result.invalid_timestamps = invalid_;
    result.timestamp_regressions = regressions_;
    for (const auto stamp : video_)
    {
        result.video_markers_ms.push_back(static_cast<double>(stamp) / 1e6);
    }
    for (const auto stamp : audio_)
    {
        result.audio_markers_ms.push_back(static_cast<double>(stamp) / 1e6);
    }
    if (video_.size() != 3 || audio_.size() != 3)
    {
        return result;
    }
    result.maximum_error_ms = 0;
    for (std::size_t index = 0; index < video_.size(); ++index)
    {
        const double offset = static_cast<double>(audio_[index] - video_[index]) / 1e6;
        result.audio_minus_video_ms.push_back(offset);
        result.maximum_error_ms =
            std::max(*result.maximum_error_ms, std::abs(offset - expected_offset_ms));
        // Check marker identity/order using the known two-second cadence.
        if (index
            && (std::abs((video_[index] - video_[index - 1]) / 1e6 - marker_interval_ms) > 40.0
                || std::abs((audio_[index] - audio_[index - 1]) / 1e6 - marker_interval_ms) > 40.0))
        {
            result.maximum_error_ms.reset();
            result.audio_minus_video_ms.clear();
            return result;
        }
    }
    result.passed = invalid_ == 0 && regressions_ == 0 && std::isfinite(expected_offset_ms)
                    && tolerance_ms >= 0 && std::isfinite(marker_interval_ms)
                    && marker_interval_ms > 0 && *result.maximum_error_ms <= tolerance_ms;
    return result;
}
} // namespace rkrobot
