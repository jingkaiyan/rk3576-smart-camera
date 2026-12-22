#pragma once

#include "object_detection.hpp"
#include <cstdint>
#include <string>

namespace rkrobot
{
struct RoiRegion
{
    double x{0.2}, y{0.15}, width{0.6}, height{0.7};
};

struct RoiSnapshot
{
    RoiRegion region;
    bool enabled{}, occupied{};
    unsigned people{};
    std::uint64_t entered{}, left{};
    std::string phase{"Disabled"};
};

// GUI-thread state machine. Coordinates always refer to the unrotated source.
// Events describe region occupancy, not identities or individual person tracks.
class RoiMonitor
{
  public:
    bool configure(RoiRegion region);
    void set_enabled(bool enabled);
    void unavailable();
    void observe(std::uint64_t frame,
                 double age_ms,
                 const std::vector<Detection>& boxes,
                 std::uint64_t now_ms);
    RoiSnapshot snapshot() const;

  private:
    void reset_observation();
    RoiSnapshot state_;
    bool sampled_{}, candidate_{};
    std::uint64_t frame_{}, sample_ms_{}, candidate_ms_{};
};
} // namespace rkrobot
