#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rkrobot
{
using ResourceClock = std::chrono::steady_clock;

struct ResourceSample
{
    bool valid{false};
    std::uint64_t total_bytes{}, available_bytes{};
    std::optional<std::uint64_t> cma_free_bytes;
    std::optional<double> cpu_percent;
    std::optional<int> temperature_millicelsius;
};

enum class ResourcePressure
{
    Normal,
    Constrained,
    Critical,
    Unavailable
};

enum class ResourceMode
{
    IdleListen,
    Observe,
    Telepresence,
    Constrained
};

struct ResourceDemand
{
    bool preview{}, recording{}, publishing{};
};

struct ResourceDecision
{
    ResourcePressure pressure{ResourcePressure::Unavailable};
    ResourceMode mode{ResourceMode::Constrained};
    const char* reason{"NoSample"};
    bool admit_new{false};
    unsigned counter_notify_ms{500};
};

// A candidate policy, not a claim of measured platform capacity.
// Existing jobs are never cancelled here. Stop/get/renew remain outside admission.
class ResourceGovernor
{
  public:
    void observe(const ResourceSample&, ResourceClock::time_point);
    ResourceDecision decision(ResourceClock::time_point, ResourceDemand = {}) const;
    std::optional<std::uint64_t> sample_age_ms(ResourceClock::time_point) const;

    const ResourceSample& sample() const
    {
        return sample_;
    }

  private:
    ResourceSample sample_;
    std::optional<ResourceClock::time_point> last_seen_, last_valid_;
    ResourcePressure pressure_{ResourcePressure::Normal};
    const char* reason_{"Normal"};
    unsigned warnings_{}, recovery_{};
};

const char* name(ResourcePressure);
const char* name(ResourceMode);

struct CpuFrequencyObservation
{
    std::string policy, related_cpus, governor;
    std::optional<std::uint64_t> current_khz, minimum_khz, maximum_khz;
};

struct DeviceFrequencyObservation
{
    std::string device;
    std::optional<std::uint64_t> current_hz;
};

struct IdleObservation
{
    unsigned states{};
    std::uint64_t usage{}, time_us{};
};

// Read-only Linux sensor adapter; missing optional readings are not zero values.
class LinuxResourceSampler
{
  public:
    ResourceSample read();

    const std::vector<CpuFrequencyObservation>& cpufreq() const
    {
        return cpufreq_;
    }

    const std::vector<DeviceFrequencyObservation>& devfreq() const
    {
        return devfreq_;
    }

    const IdleObservation& idle() const
    {
        return idle_;
    }

    const std::string& online() const
    {
        return online_;
    }

  private:
    std::optional<std::uint64_t> cpu_total_, cpu_idle_;
    std::vector<CpuFrequencyObservation> cpufreq_;
    std::vector<DeviceFrequencyObservation> devfreq_;
    IdleObservation idle_;
    std::string online_;
};
} // namespace rkrobot
