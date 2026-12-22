#include "roi_monitor.hpp"
#include <cmath>

namespace rkrobot
{
namespace
{
constexpr std::uint64_t maximum_age_ms = 500;
constexpr std::uint64_t enter_ms = 500;
constexpr std::uint64_t leave_ms = 800;

bool in_region(const Detection& box, const RoiRegion& region)
{
    if (box.category != 0 || !std::isfinite(box.score) || box.score < 0.4f || !std::isfinite(box.x)
        || !std::isfinite(box.y) || !std::isfinite(box.width) || !std::isfinite(box.height)
        || box.width <= 0 || box.height <= 0 || box.x < 0 || box.y < 0
        || box.x + box.width > 1.00001 || box.y + box.height > 1.00001)
    {
        return false;
    }
    const auto x = box.x + box.width / 2;
    const auto y = box.y + box.height / 2;
    return x >= region.x && x <= region.x + region.width && y >= region.y
           && y <= region.y + region.height;
}
} // namespace

bool RoiMonitor::configure(RoiRegion region)
{
    if (!std::isfinite(region.x) || !std::isfinite(region.y) || !std::isfinite(region.width)
        || !std::isfinite(region.height) || region.x < 0 || region.y < 0 || region.width < 0.05
        || region.height < 0.05 || region.x + region.width > 1.000001
        || region.y + region.height > 1.000001)
    {
        return false;
    }
    state_.region = region;
    reset_observation();
    return true;
}

void RoiMonitor::reset_observation()
{
    sampled_ = candidate_ = false;
    frame_ = sample_ms_ = candidate_ms_ = 0;
    state_.people = 0;
    state_.occupied = false;
    state_.phase = state_.enabled ? "Waiting" : "Disabled";
}

void RoiMonitor::set_enabled(bool enabled)
{
    state_.enabled = enabled;
    reset_observation();
}

void RoiMonitor::unavailable()
{
    reset_observation(); // Missing detections must never manufacture a leave event.
}

void RoiMonitor::observe(std::uint64_t frame,
                         double age_ms,
                         const std::vector<Detection>& boxes,
                         std::uint64_t now_ms)
{
    if (!state_.enabled)
    {
        return;
    }
    if (!frame || !std::isfinite(age_ms) || age_ms < 0 || age_ms > maximum_age_ms
        || age_ms > now_ms)
    {
        unavailable();
        return;
    }
    const auto timestamp = now_ms - static_cast<std::uint64_t>(age_ms);
    if (sampled_ && frame == frame_)
    {
        return; // Repainting one result cannot satisfy the dwell requirement.
    }
    if (sampled_
        && (frame < frame_ || timestamp < sample_ms_ || timestamp - sample_ms_ > maximum_age_ms))
    {
        unavailable();
    }
    state_.people = 0;
    for (const auto& box : boxes)
    {
        if (in_region(box, state_.region))
        {
            ++state_.people;
        }
    }
    const bool present = state_.people > 0;
    if (!sampled_ || present != candidate_)
    {
        candidate_ = present;
        candidate_ms_ = timestamp;
    }
    sampled_ = true;
    frame_ = frame;
    sample_ms_ = timestamp;
    if (present == state_.occupied)
    {
        state_.phase = present ? "Occupied" : "Clear";
        return;
    }
    const auto dwell = present ? enter_ms : leave_ms;
    if (timestamp - candidate_ms_ < dwell)
    {
        state_.phase = present ? "Entering" : "Leaving";
        return;
    }
    state_.occupied = present;
    if (present)
    {
        ++state_.entered;
    }
    else
    {
        ++state_.left;
    }
    state_.phase = present ? "Occupied" : "Clear";
}

RoiSnapshot RoiMonitor::snapshot() const
{
    return state_;
}
} // namespace rkrobot
