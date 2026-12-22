#pragma once
#include <chrono>
#include <cstdint>
#include <optional>

namespace rkrobot
{
// Owner-thread retry plan for shared input teardown/rebuild. No threads, timers,
// device access or callbacks. The caller releases consumers before take_retry.
class NetworkRecovery
{
  public:
    using Clock = std::chrono::steady_clock;
    void begin();
    void cancel();
    bool schedule(Clock::time_point now);
    bool take_retry(Clock::time_point now);
    void progressed();
    bool expired(Clock::time_point now) const;

    bool waiting() const
    {
        return waiting_;
    }

    unsigned retries() const
    {
        return retries_;
    }

    std::uint64_t generation() const
    {
        return generation_;
    }

  private:
    bool enabled_{false}, waiting_{false};
    unsigned retries_{};
    std::uint64_t generation_{};
    Clock::time_point next_{};
    std::optional<Clock::time_point> outage_;
};
} // namespace rkrobot
