#include "frequency_lease.hpp"
#include <algorithm>
#include <stdexcept>

namespace rkrobot
{
namespace
{
bool supported(const FrequencyState& state, unsigned value)
{
    return value <= state.maximum
           && std::find(state.available.begin(), state.available.end(), value)
                  != state.available.end();
}
} // namespace

FrequencyLease::FrequencyLease(IFrequencyPort& port)
    : port_(port)
{
}

void FrequencyLease::restore()
{
    const auto intent = port_.load();
    if (!intent)
    {
        return;
    }
    if (intent->boot != port_.boot_id())
    {
        port_.clear(); // Boot-local sysfs intent must never change a new boot.
        return;
    }
    const auto current = port_.read();
    if (current.minimum == intent->original)
    {
        // Reassert the original value: an interrupted sysfs store may still be settling.
        port_.write_minimum(intent->original);
        port_.clear();
        return;
    }
    if (current.minimum != intent->applied)
    {
        port_.clear(); // Preserve a different actor's new minimum.
        faulted_ = true;
        state_ = "ExternalChange";
        return;
    }
    if (!supported(current, intent->original))
    {
        throw std::runtime_error("Original floor no longer supported; intent retained");
    }
    port_.write_minimum(intent->original);
    if (port_.read().minimum != intent->original)
    {
        throw std::runtime_error("Floor restoration not confirmed; intent retained");
    }
    port_.clear();
}

void FrequencyLease::recover()
{
    deadline_.reset();
    held_minimum_.reset();
    restore();
    if (!faulted_)
    {
        state_ = "Idle";
    }
}

bool FrequencyLease::renew(FrequencyClock::time_point now)
{
    tick(now);
    if (faulted_)
    {
        return false;
    }
    const auto current = port_.read();
    if (deadline_)
    {
        if (!held_minimum_ || current.minimum != *held_minimum_)
        {
            release();
            faulted_ = true;
            state_ = "ExternalChange";
            return false;
        }
        deadline_ = now + std::chrono::milliseconds(2500);
        return true;
    }
    if (current.minimum > current.maximum || !supported(current, current.minimum)
        || !supported(current, floor_khz))
    {
        state_ = "Unsupported";
        return false;
    }
    if (current.minimum >= floor_khz)
    {
        state_ = "Satisfied"; // Do not lower or later restore someone else's floor.
    }
    else
    {
        port_.save({current.minimum, floor_khz, port_.boot_id()});
        port_.write_minimum(floor_khz);
        if (port_.read().minimum != floor_khz)
        {
            throw std::runtime_error("Applied floor not confirmed; intent retained");
        }
        state_ = "Active";
    }
    held_minimum_ = state_ == "Active" ? floor_khz : current.minimum;
    deadline_ = now + std::chrono::milliseconds(2500);
    return true;
}

void FrequencyLease::release()
{
    deadline_.reset();
    held_minimum_.reset();
    restore();
    if (!faulted_)
    {
        state_ = "Idle";
    }
}

void FrequencyLease::tick(FrequencyClock::time_point now)
{
    if (deadline_ && now >= *deadline_)
    {
        release();
    }
}
} // namespace rkrobot
