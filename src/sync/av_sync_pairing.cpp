#include "av_sync_pairing.hpp"
#include <algorithm>
#include <cmath>

namespace rkrobot
{
namespace
{
bool valid(const AvEventInterval& interval)
{
    return interval.earliest_ns >= 0 && interval.latest_ns >= interval.earliest_ns;
}

double ms(std::int64_t ns)
{
    return static_cast<double>(ns) / 1000000.0;
}
} // namespace

AvPairedResult measure_av_event_pairs(const std::vector<AvEventPair>& pairs,
                                      double expected_offset_ms,
                                      double tolerance_ms)
{
    AvPairedResult result;
    if (!std::isfinite(expected_offset_ms) || !std::isfinite(tolerance_ms) || tolerance_ms < 0)
    {
        result.reason = "invalid_settings";
        return result;
    }
    if (pairs.size() < 3 || pairs.size() > 16)
    {
        result.reason = "expected_3_to_16_reviewed_pairs";
        return result;
    }
    for (std::size_t i = 0; i < pairs.size(); ++i)
    {
        const auto& pair = pairs[i];
        if (!valid(pair.video) || !valid(pair.audio))
        {
            result.reason = "invalid_event_interval";
            return result;
        }
        if (i
            && (pair.video.earliest_ns <= pairs[i - 1].video.latest_ns
                || pair.audio.earliest_ns <= pairs[i - 1].audio.latest_ns))
        {
            result.reason = "overlapping_or_reordered_events";
            return result;
        }
        // An annotation covering many frames cannot establish a contact time.
        if (pair.video.latest_ns - pair.video.earliest_ns > 100000000
            || pair.audio.latest_ns - pair.audio.earliest_ns > 100000000)
        {
            result.reason = "event_uncertainty_exceeds_100ms";
            return result;
        }
    }
    std::vector<double> midpoints;
    double maximum_error = 0;
    for (const auto& pair : pairs)
    {
        const AvOffsetInterval offset{ms(pair.audio.earliest_ns - pair.video.latest_ns),
                                      ms(pair.audio.latest_ns - pair.video.earliest_ns)};
        result.audio_minus_video.push_back(offset);
        midpoints.push_back((offset.earliest_ms + offset.latest_ms) / 2);
        maximum_error = std::max(maximum_error,
                                 std::max(std::abs(offset.earliest_ms - expected_offset_ms),
                                          std::abs(offset.latest_ms - expected_offset_ms)));
    }
    std::sort(midpoints.begin(), midpoints.end());
    const auto middle = midpoints.size() / 2;
    result.median_offset_ms =
        midpoints.size() % 2 ? midpoints[middle] : (midpoints[middle - 1] + midpoints[middle]) / 2;
    result.spread_ms = midpoints.back() - midpoints.front();
    result.measured = true;
    result.maximum_error_ms = maximum_error;
    result.passed = maximum_error <= tolerance_ms;
    result.reason = result.passed ? "within_tolerance" : "outside_tolerance";
    return result;
}
} // namespace rkrobot
