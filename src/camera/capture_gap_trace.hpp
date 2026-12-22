#pragma once
#include <cstdint>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace rkrobot
{
// Opt-in diagnostic only. Owns descriptors, never creates or removes trace instances.
class CaptureGapTrace
{
  public:
    CaptureGapTrace() = default;
    CaptureGapTrace(const CaptureGapTrace&) = delete;
    CaptureGapTrace& operator=(const CaptureGapTrace&) = delete;
    ~CaptureGapTrace() { reset(); }

    void reset()
    {
        if (marker_ >= 0)
            close(marker_);
        if (control_ >= 0)
            close(control_);
        marker_ = control_ = -1;
    }

    void arm(const std::string& directory)
    {
        reset();
        marker_ = open((directory + "/trace_marker").c_str(), O_WRONLY | O_CLOEXEC);
        control_ = open((directory + "/tracing_on").c_str(), O_WRONLY | O_CLOEXEC);
        if (marker_ < 0 || control_ < 0)
        {
            reset();
            throw std::runtime_error("Cannot arm private capture gap trace");
        }
    }

    // Marker precedes freeze. Freeze still executes if recording the marker fails.
    bool freeze(std::uint32_t previous, std::uint32_t current, std::uint64_t timestamp_us)
    {
        if (control_ < 0)
            return false;
        const auto message = "capture_gap previous=" + std::to_string(previous)
                             + " current=" + std::to_string(current)
                             + " timestamp_us=" + std::to_string(timestamp_us) + "\n";
        const bool recorded = write(marker_, message.data(), message.size())
                              == static_cast<ssize_t>(message.size());
        const bool stopped = write(control_, "0", 1) == 1;
        reset(); // One-shot: preserve the first fault, even if more gaps follow.
        if (!recorded || !stopped)
            throw std::runtime_error("Capture gap trace marker/freeze failed");
        return true;
    }

  private:
    int marker_{-1}, control_{-1};
};
} // namespace rkrobot
