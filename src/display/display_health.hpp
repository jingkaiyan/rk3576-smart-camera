#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace rkrobot
{
enum class ObservedProcess
{
    Unknown,
    Alive,
    Exited,
    Reused
};

// Evidence is mirror publication progress, not camera motion or local scanout.
class DisplayHealth
{
  public:
    explicit DisplayHealth(std::string boot)
        : boot_(std::move(boot))
    {
    }

    const char* observe(std::uint64_t now,
                        const std::string& boot,
                        ObservedProcess process,
                        std::optional<std::uint64_t> frames)
    {
        if (terminal_)
        {
            return terminal_;
        }
        if (sampled_ && now < previous_)
        {
            return terminal_ = "ClockError";
        }
        previous_ = now;
        sampled_ = true;
        if (boot.empty())
        {
            return "Unknown";
        }
        if (boot != boot_)
        {
            return terminal_ = "BootChanged";
        }
        if (process == ObservedProcess::Exited)
        {
            return terminal_ = "ProcessExited";
        }
        if (process == ObservedProcess::Reused)
        {
            return terminal_ = "IdentityChanged";
        }
        if (process != ObservedProcess::Alive || !frames)
        {
            return "Unknown";
        }
        if (!frames_)
        {
            frames_ = frames;
            progressed_ = now;
            return "Observing";
        }
        if (*frames < *frames_)
        {
            return terminal_ = "CounterReset";
        }
        if (*frames > *frames_)
        {
            frames_ = frames;
            progressed_ = now;
            seen_progress_ = true;
        }
        if (now - progressed_ >= 5000)
        {
            return "MirrorStalled";
        }
        return seen_progress_ ? "MirrorProgressing" : "Observing";
    }

  private:
    std::string boot_;
    const char* terminal_{};
    std::optional<std::uint64_t> frames_;
    std::uint64_t previous_{}, progressed_{};
    bool sampled_{}, seen_progress_{};
};
} // namespace rkrobot
