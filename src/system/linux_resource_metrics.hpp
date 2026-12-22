#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace rkrobot
{
struct CpuCounters
{
    std::uint64_t total{}, idle{};
};

struct ProcessCounters
{
    std::uint64_t pid{}, start_ticks{}, cpu_ticks{}, rss_pages{}, threads{};
    char state{};
};

struct MemoryCounters
{
    std::uint64_t total_bytes{};
    std::optional<std::uint64_t> available_bytes, cma_total_bytes, cma_free_bytes;
};

// Rockchip devfreq load: busiest-channel activity, not aggregate DDR bytes/s.
struct DmcLoadCounters
{
    std::uint64_t busy_channel_percent{}, frequency_hz{};
};

std::optional<DmcLoadCounters> parse_dmc_load(const std::string& text);

std::optional<CpuCounters> parse_cpu_counters(const std::string& text);
std::optional<ProcessCounters> parse_process_counters(const std::string& text);
std::optional<MemoryCounters> parse_memory_counters(const std::string& text);
std::optional<double> system_cpu_percent(CpuCounters previous, CpuCounters current);
std::optional<double> process_cpu_percent(ProcessCounters previous,
                                          ProcessCounters current,
                                          double elapsed_seconds,
                                          std::uint64_t ticks_per_second);

// Fixed-size online regression. A trend is not proof of a memory leak.
class ResourceTrend
{
  public:
    bool add(double seconds, double value);
    std::optional<double> slope_per_second() const;
    std::optional<double> change() const;

    std::uint64_t samples() const
    {
        return count_;
    }

  private:
    std::uint64_t count_{};
    double first_time_{}, last_time_{}, first_value_{}, last_value_{};
    double mean_x_{}, mean_y_{}, xx_{}, xy_{};
};
} // namespace rkrobot
