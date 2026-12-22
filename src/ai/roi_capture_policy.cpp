#include "roi_capture_policy.hpp"

namespace rkrobot
{
void RoiCapturePolicy::arm(bool enabled, std::uint64_t entries)
{
    state_.enabled = enabled;
    consumed_ = entries;
    state_.reason = enabled ? "Armed" : "Disabled";
    // Toggling the switch must not reset the process limit or an in-flight result.
}

bool RoiCapturePolicy::evaluate(std::uint64_t entries, bool ready, bool busy, std::uint64_t now_ms)
{
    if (entries < consumed_)
    {
        arm(false, entries); // A new event source requires explicit re-arming.
        return false;
    }
    if (entries == consumed_)
    {
        return false;
    }
    const auto new_entries = entries - consumed_;
    consumed_ = entries;
    if (!state_.enabled)
    {
        return false;
    }
    state_.skipped += new_entries - 1;
    if (!ready)
    {
        state_.reason = "Unavailable";
    }
    else if (busy || state_.pending)
    {
        state_.reason = "Busy";
    }
    else if (state_.attempted >= session_limit)
    {
        state_.reason = "Limit";
    }
    else if (attempted_before_
             && (now_ms < last_attempt_ms_ || now_ms - last_attempt_ms_ < cooldown_ms))
    {
        state_.reason = "Cooldown";
    }
    else
    {
        last_attempt_ms_ = now_ms;
        attempted_before_ = true;
        ++state_.attempted;
        state_.pending = true;
        state_.reason = "Capturing";
        return true;
    }
    ++state_.skipped;
    return false;
}

void RoiCapturePolicy::finish(bool saved)
{
    if (!state_.pending)
    {
        return;
    }
    state_.pending = false;
    if (saved)
    {
        ++state_.saved;
    }
    else
    {
        ++state_.failed;
    }
    state_.reason = saved ? "Saved" : "Failed";
}

RoiCaptureState RoiCapturePolicy::snapshot() const
{
    return state_;
}
} // namespace rkrobot
