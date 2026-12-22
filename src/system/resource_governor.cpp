#include "resource_governor.hpp"
#include <cmath>

namespace rkrobot
{
namespace
{
constexpr std::uint64_t mib = 1024 * 1024;

bool valid(const ResourceSample& sample)
{
    return sample.valid && sample.total_bytes > 0 && sample.available_bytes <= sample.total_bytes
           && (!sample.cpu_percent
               || (std::isfinite(*sample.cpu_percent) && *sample.cpu_percent >= 0
                   && *sample.cpu_percent <= 100))
           && (!sample.temperature_millicelsius
               || (*sample.temperature_millicelsius >= -40000
                   && *sample.temperature_millicelsius <= 150000));
}
} // namespace

const char* name(ResourcePressure pressure)
{
    switch (pressure)
    {
    case ResourcePressure::Normal:
        return "Normal";
    case ResourcePressure::Constrained:
        return "Constrained";
    case ResourcePressure::Critical:
        return "Critical";
    case ResourcePressure::Unavailable:
        return "Unavailable";
    }
    return "Unavailable";
}

const char* name(ResourceMode mode)
{
    switch (mode)
    {
    case ResourceMode::IdleListen:
        return "IdleListen";
    case ResourceMode::Observe:
        return "Observe";
    case ResourceMode::Telepresence:
        return "Telepresence";
    case ResourceMode::Constrained:
        return "Constrained";
    }
    return "Constrained";
}

void ResourceGovernor::observe(const ResourceSample& sample, ResourceClock::time_point now)
{
    if (last_seen_ && now <= *last_seen_)
    {
        return;
    }
    // Repeated updates cannot accelerate the hysteresis counter.
    if (last_seen_ && now - *last_seen_ < std::chrono::milliseconds(900))
    {
        return;
    }
    last_seen_ = now;
    if (!valid(sample))
    {
        warnings_ = 0;
        recovery_ = 0;
        return;
    }
    const bool gap = last_valid_ && now - *last_valid_ > std::chrono::milliseconds(2500);
    sample_ = sample;
    last_valid_ = now;
    const bool hot = sample.temperature_millicelsius && *sample.temperature_millicelsius >= 90000;
    const bool low = sample.available_bytes < 256 * mib;
    if (hot || low)
    {
        pressure_ = ResourcePressure::Critical;
        reason_ = hot ? "CriticalTemperature" : "CriticalMemory";
        warnings_ = recovery_ = 0;
        return;
    }
    if (gap)
    {
        pressure_ = ResourcePressure::Unavailable;
        reason_ = "SampleGap";
        recovery_ = 0;
    }
    const bool warning_temperature =
        sample.temperature_millicelsius && *sample.temperature_millicelsius >= 80000;
    const bool warning_memory = sample.available_bytes < 512 * mib;
    const bool warning_cpu = sample.cpu_percent && *sample.cpu_percent >= 90;
    const bool recovered =
        sample.available_bytes >= 768 * mib
        && (!sample.temperature_millicelsius || *sample.temperature_millicelsius <= 75000)
        && (!sample.cpu_percent || *sample.cpu_percent <= 70);
    if (pressure_ != ResourcePressure::Normal)
    {
        recovery_ = recovered ? recovery_ + 1 : 0;
        if (recovery_ >= 5)
        {
            pressure_ = ResourcePressure::Normal;
            reason_ = "Normal";
            recovery_ = warnings_ = 0;
        }
        return;
    }
    warnings_ = warning_temperature || warning_memory || warning_cpu ? warnings_ + 1 : 0;
    if (warnings_ >= 2)
    {
        pressure_ = ResourcePressure::Constrained;
        reason_ = warning_temperature ? "Temperature" : warning_memory ? "Memory" : "CpuLoad";
        warnings_ = 0;
    }
}

ResourceDecision ResourceGovernor::decision(ResourceClock::time_point now,
                                            ResourceDemand demand) const
{
    ResourceDecision result;
    if (!last_valid_ || now < *last_valid_ || now - *last_valid_ > std::chrono::milliseconds(2500))
    {
        result.reason = last_valid_ ? "StaleSample" : "NoSample";
        return result;
    }
    result.pressure = pressure_;
    result.reason = reason_;
    if (pressure_ != ResourcePressure::Normal)
    {
        return result;
    }
    result.mode = demand.recording || demand.publishing ? ResourceMode::Telepresence
                  : demand.preview                      ? ResourceMode::Observe
                                                        : ResourceMode::IdleListen;
    result.admit_new = true;
    result.counter_notify_ms = 100;
    return result;
}

std::optional<std::uint64_t> ResourceGovernor::sample_age_ms(ResourceClock::time_point now) const
{
    if (!last_valid_ || now < *last_valid_)
    {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now - *last_valid_).count());
}
} // namespace rkrobot
