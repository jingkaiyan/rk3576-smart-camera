#pragma once
#include <cstdint>
#include <optional>

namespace rkrobot
{
enum class TimestampFault
{
    None,
    Missing,
    Duplicate,
    Backward,
    ForwardJump,
    Discontinuity
};

const char* timestamp_fault_name(TimestampFault fault) noexcept;

// One source epoch, two decoded tracks. Caller serializes access.
// A failure stays latched until the source is rebuilt; no implicit timestamp repair.
class InputTimestampGuard
{
  public:
    TimestampFault observe(bool audio, std::optional<std::int64_t> pts_ns, bool discontinuity);

    TimestampFault fault() const noexcept
    {
        return fault_;
    }

    std::uint64_t rejected() const noexcept
    {
        return rejected_;
    }

  private:
    std::optional<std::int64_t> video_, audio_;
    TimestampFault fault_{TimestampFault::None};
    std::uint64_t rejected_{};
};
} // namespace rkrobot
