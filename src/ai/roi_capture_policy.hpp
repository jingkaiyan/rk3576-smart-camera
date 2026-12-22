#pragma once

#include <cstdint>
#include <string>

namespace rkrobot
{
struct RoiCaptureState
{
    bool enabled{}, pending{};
    std::uint64_t attempted{}, saved{}, failed{}, skipped{};
    std::string reason{"Disabled"};
};

// Consume entry counters once. Busy/cooling events are discarded, never queued.
class RoiCapturePolicy
{
  public:
    void arm(bool enabled, std::uint64_t entries);
    bool evaluate(std::uint64_t entries, bool ready, bool busy, std::uint64_t now_ms);
    void finish(bool saved);
    RoiCaptureState snapshot() const;

    static constexpr std::uint64_t cooldown_ms = 10000;
    static constexpr std::uint64_t session_limit = 20;

  private:
    RoiCaptureState state_;
    std::uint64_t consumed_{}, last_attempt_ms_{};
    bool attempted_before_{};
};
} // namespace rkrobot
