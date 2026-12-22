#include "av_reference_match.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace rkrobot
{
namespace
{
double motion(const ReferenceVideoFrame& a, const ReferenceVideoFrame& b)
{
    double sum = 0;
    for (std::size_t i = 0; i < reference_luma_size; ++i)
    {
        sum += std::abs(int(a.luma[i]) - int(b.luma[i]));
    }
    return sum / reference_luma_size;
}

double difference_score(const ReferenceVideoFrame& a,
                        const ReferenceVideoFrame& previous_a,
                        const ReferenceVideoFrame& b,
                        const ReferenceVideoFrame& previous_b)
{
    double product = 0, a2 = 0, b2 = 0;
    for (std::size_t i = 0; i < reference_luma_size; ++i)
    {
        const double x = int(a.luma[i]) - int(previous_a.luma[i]);
        const double y = int(b.luma[i]) - int(previous_b.luma[i]);
        product += x * y;
        a2 += x * x;
        b2 += y * y;
    }
    return a2 > 0 && b2 > 0 ? product / std::sqrt(a2 * b2) : 0;
}

bool valid(const ReferenceTrace& trace)
{
    if (trace.video.size() < 60 || trace.video.size() > 3600 || trace.audio.size() < 100
        || trace.audio.size() > 60000)
    {
        return false;
    }
    std::int64_t previous = -1;
    for (const auto& frame : trace.video)
    {
        if (frame.pts_ns <= previous || frame.pts_ns > 60000000000LL)
        {
            return false;
        }
        previous = frame.pts_ns;
    }
    previous = -1;
    for (const auto& point : trace.audio)
    {
        if (point.pts_ns <= previous || point.pts_ns > 60000000000LL || !std::isfinite(point.energy)
            || point.energy < 0)
        {
            return false;
        }
        previous = point.pts_ns;
    }
    return true;
}

std::vector<double> grid(const std::vector<ReferenceAudioPoint>& points)
{
    const auto last = std::llround(double(points.back().pts_ns) / 1e6);
    if (last > 60000 || last < 0)
    {
        return {};
    }
    std::vector<double> values(last + 1, std::numeric_limits<double>::quiet_NaN());
    for (const auto& point : points)
    {
        const auto index = std::llround(double(point.pts_ns) / 1e6);
        if (index < 0 || index > last || std::isfinite(values[index]))
        {
            return {};
        }
        values[index] = point.energy;
    }
    return values;
}

double correlate(const std::vector<double>& a,
                 const std::vector<double>& b,
                 int begin,
                 int end,
                 int shift,
                 int stride)
{
    double x = 0, y = 0, xx = 0, yy = 0, xy = 0;
    int count = 0, expected = 0;
    for (int i = begin; i <= end; i += stride)
    {
        ++expected;
        const int j = i + shift;
        if (i < 0 || j < 0 || std::size_t(i) >= a.size() || std::size_t(j) >= b.size()
            || !std::isfinite(a[i]) || !std::isfinite(b[j]))
        {
            continue;
        }
        const auto av = a[i], bv = b[j];
        x += av;
        y += bv;
        xx += av * av;
        yy += bv * bv;
        xy += av * bv;
        ++count;
    }
    if (count < 32 || count < expected * .95)
    {
        return -1;
    }
    const auto vx = xx - x * x / count, vy = yy - y * y / count;
    return vx > 1e-10 && vy > 1e-10 ? (xy - x * y / count) / std::sqrt(vx * vy) : -1;
}
} // namespace

ReferenceMatchResult match_av_reference(const ReferenceTrace& reference,
                                        const ReferenceTrace& output,
                                        const std::vector<std::int64_t>& marker_times_ns,
                                        double added_tolerance_ms)
{
    ReferenceMatchResult result;
    auto reject = [&](const char* reason)
    {
        result.reason = reason;
        return result;
    };
    if (!valid(reference) || !valid(output) || output.video.size() > reference.video.size()
        || marker_times_ns.size() < 3 || marker_times_ns.size() > 16
        || !std::isfinite(added_tolerance_ms) || added_tolerance_ms < 0)
    {
        return reject("invalid_reference_input");
    }
    std::vector<std::size_t> moving;
    for (std::size_t i = 1; i < output.video.size(); ++i)
    {
        if (motion(output.video[i], output.video[i - 1]) >= 1)
        {
            moving.push_back(i);
        }
    }
    std::sort(moving.begin(),
              moving.end(),
              [&](auto a, auto b)
              {
                  return motion(output.video[a], output.video[a - 1])
                         > motion(output.video[b], output.video[b - 1]);
              });
    if (moving.size() < 8)
    {
        return reject("insufficient_video_motion");
    }
    moving.resize(std::min<std::size_t>(24, moving.size()));
    double best = -2, second = -2;
    for (std::size_t start = 0; start <= reference.video.size() - output.video.size(); ++start)
    {
        double score = 0;
        for (const auto i : moving)
        {
            score += difference_score(output.video[i],
                                      output.video[i - 1],
                                      reference.video[start + i],
                                      reference.video[start + i - 1]);
        }
        score /= moving.size();
        if (score > best)
        {
            second = best;
            best = score;
            result.first_reference_frame = start;
        }
        else
        {
            second = std::max(second, score);
        }
    }
    result.video_score = best;
    result.video_margin = best - second;
    if (best < .90 || result.video_margin < .015)
    {
        return reject("ambiguous_video_alignment");
    }
    std::vector<double> shifts;
    for (std::size_t i = 0; i < output.video.size(); ++i)
    {
        const auto& ref = reference.video[result.first_reference_frame + i];
        shifts.push_back(double(output.video[i].pts_ns - ref.pts_ns) / 1e6);
        result.luma_error += motion(output.video[i], ref);
    }
    result.luma_error /= output.video.size();
    std::sort(shifts.begin(), shifts.end());
    result.video_shift_ms = shifts[shifts.size() / 2];
    result.video_time_range_ms = shifts.back() - shifts.front();
    if (result.luma_error > 8 || result.video_time_range_ms > 5)
    {
        return reject("video_content_or_cadence_changed");
    }
    const auto ref_grid = grid(reference.audio), out_grid = grid(output.audio);
    if (ref_grid.empty() || out_grid.empty())
    {
        return reject("invalid_audio_grid");
    }
    const auto begin = int(reference.video[result.first_reference_frame].pts_ns / 1000000) + 200;
    const auto end =
        int(reference.video[result.first_reference_frame + output.video.size() - 1].pts_ns
            / 1000000)
        - 200;
    if (end - begin < 3000)
    {
        return reject("insufficient_content_overlap");
    }
    const int predicted = int(std::llround(*result.video_shift_ms));
    int best_shift = predicted;
    best = -2;
    for (int shift = predicted - 250; shift <= predicted + 250; ++shift)
    {
        const auto score = correlate(ref_grid, out_grid, begin, end, shift, 5);
        if (score > best)
        {
            best = score;
            best_shift = shift;
        }
    }
    result.audio_score = best;
    result.audio_shift_ms = best_shift;
    if (best < .80)
    {
        return reject("audio_content_mismatch");
    }
    std::int64_t previous_marker = -1;
    for (const auto ns : marker_times_ns)
    {
        if (ns <= previous_marker)
        {
            return reject("invalid_marker_order");
        }
        previous_marker = ns;
        const int centre = int(std::llround(double(ns) / 1e6));
        best = -2;
        int local_shift = best_shift;
        for (int shift = best_shift - 12; shift <= best_shift + 12; ++shift)
        {
            const auto score = correlate(ref_grid, out_grid, centre - 80, centre + 110, shift, 1);
            if (score > best)
            {
                best = score;
                local_shift = shift;
            }
        }
        if (best < .85)
        {
            return reject("reviewed_audio_marker_missing");
        }
        result.markers.push_back(
            {double(ns) / 1e6, double(local_shift), local_shift - *result.video_shift_ms, best});
    }
    result.measured = true;
    result.passed = std::all_of(result.markers.begin(),
                                result.markers.end(),
                                [&](const auto& m)
                                {
                                    return std::abs(m.added_audio_minus_video_ms)
                                               + result.video_time_range_ms / 2 + 1
                                           <= added_tolerance_ms;
                                });
    result.reason = result.passed ? "within_added_drift_budget" : "added_av_drift_exceeds_budget";
    return result;
}
} // namespace rkrobot
