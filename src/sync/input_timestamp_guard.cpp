#include "input_timestamp_guard.hpp"

namespace rkrobot
{
const char* timestamp_fault_name(TimestampFault fault) noexcept
{
    switch (fault)
    {
    case TimestampFault::None:
        return "";
    case TimestampFault::Missing:
        return "missing_pts";
    case TimestampFault::Duplicate:
        return "duplicate_pts";
    case TimestampFault::Backward:
        return "backward_pts";
    case TimestampFault::ForwardJump:
        return "forward_jump";
    case TimestampFault::Discontinuity:
        return "new_timestamp_epoch";
    }
    return "unknown_timestamp_fault";
}

TimestampFault
InputTimestampGuard::observe(bool audio, std::optional<std::int64_t> pts_ns, bool discontinuity)
{
    auto& previous = audio ? audio_ : video_;
    if (fault_ == TimestampFault::None)
    {
        if (!pts_ns || *pts_ns < 0)
        {
            fault_ = TimestampFault::Missing;
        }
        else if (previous)
        {
            if (discontinuity)
            {
                fault_ = TimestampFault::Discontinuity;
            }
            else if (*pts_ns < *previous)
            {
                fault_ = TimestampFault::Backward;
            }
            else if (*pts_ns == *previous)
            {
                fault_ = TimestampFault::Duplicate;
            }
            else if (*pts_ns - *previous > 2000000000LL)
            {
                // Matches the existing interactive input's two-second stall budget.
                fault_ = TimestampFault::ForwardJump;
            }
        }
    }
    if (fault_ != TimestampFault::None)
    {
        ++rejected_;
    }
    else
    {
        previous = pts_ns;
    }
    return fault_;
}
} // namespace rkrobot
