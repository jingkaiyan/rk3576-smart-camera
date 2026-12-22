#pragma once
#include "input_timestamp_guard.hpp"
#include <gst/gst.h>
#include <mutex>

namespace rkrobot
{
struct TimestampGuardSnapshot
{
    TimestampFault fault{};
    std::uint64_t rejected{};
};

// Runs on decoded sink pads before sink clock scheduling and handoff delivery.
// Stop the pipeline before destruction. State changes belong to the control owner.
class GstTimestampGuard
{
  public:
    ~GstTimestampGuard();
    void attach(GstElement* pipeline);
    TimestampGuardSnapshot snapshot() const;

  private:
    static GstPadProbeReturn inspect(GstPad*, GstPadProbeInfo*, gpointer) noexcept;
    GstPad* video_{nullptr};
    GstPad* audio_{nullptr};
    gulong video_probe_{}, audio_probe_{};
    mutable std::mutex mutex_;
    InputTimestampGuard guard_;
};
} // namespace rkrobot
