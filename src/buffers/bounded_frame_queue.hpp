#pragma once
#include <cstddef>
#include <deque>
#include <stdexcept>
#include <utility>

namespace rkrobot
{
// Stores existing frame leases, never pixel allocations. The caller serializes
// access. Preserve short bursts; discard the oldest only on actual overflow.
template <typename Frame, std::size_t Capacity> class BoundedFrameQueue
{
    static_assert(Capacity > 0, "Frame queue must have positive capacity");

  public:
    bool push(Frame frame)
    {
        const bool overflow = frames_.size() == Capacity;
        if (overflow)
        {
            frames_.pop_front();
        }
        frames_.push_back(std::move(frame));
        return overflow;
    }

    Frame take()
    {
        if (frames_.empty())
        {
            throw std::logic_error("Empty frame queue");
        }
        Frame frame = std::move(frames_.front());
        frames_.pop_front();
        return frame;
    }

    bool empty() const noexcept
    {
        return frames_.empty();
    }

    std::size_t size() const noexcept
    {
        return frames_.size();
    }

    void clear() noexcept
    {
        frames_.clear();
    }

  private:
    std::deque<Frame> frames_;
};
} // namespace rkrobot
