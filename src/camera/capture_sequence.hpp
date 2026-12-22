#pragma once
#include <cstdint>

namespace rkrobot
{
enum class SequenceKind { Consecutive, Gap, Duplicate, Backward };
struct SequenceStep
{
    SequenceKind kind;
    std::uint32_t missing;
};

// V4L2 sequence is 32-bit. Compare modulo 2^32; a forward distance must
// be less than half the range. A larger jump is a reset/backward event.
constexpr SequenceStep compare_capture_sequence(std::uint32_t previous, std::uint32_t current)
{
    const std::uint32_t delta = current - previous;
    if (delta == 0)
        return {SequenceKind::Duplicate, 0};
    if (delta == 1)
        return {SequenceKind::Consecutive, 0};
    if (delta < 0x80000000u)
        return {SequenceKind::Gap, delta - 1};
    return {SequenceKind::Backward, 0};
}
} // namespace rkrobot
