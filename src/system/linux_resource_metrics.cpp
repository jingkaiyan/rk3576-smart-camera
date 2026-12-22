#include "linux_resource_metrics.hpp"
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <sstream>
#include <vector>

namespace rkrobot
{
namespace
{
std::optional<std::uint64_t> integer(const std::string& value)
{
    std::uint64_t result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
    {
        return std::nullopt;
    }
    return result;
}

bool add(std::uint64_t& value, std::uint64_t amount)
{
    if (amount > std::numeric_limits<std::uint64_t>::max() - value)
    {
        return false;
    }
    value += amount;
    return true;
}
} // namespace

std::optional<DmcLoadCounters> parse_dmc_load(const std::string& text)
{
    std::istringstream stream(text);
    std::string value, extra;
    if (!(stream >> value) || stream >> extra || value.size() < 5
        || value.compare(value.size() - 2, 2, "Hz") != 0)
    {
        return std::nullopt;
    }
    const auto separator = value.find('@');
    if (separator == std::string::npos)
    {
        return std::nullopt;
    }
    const auto busy = integer(value.substr(0, separator));
    const auto frequency = integer(value.substr(separator + 1, value.size() - separator - 3));
    if (!busy || !frequency || *frequency == 0)
    {
        return std::nullopt;
    }
    // Preserve the driver's value; do not hide anomalous samples by clamping to 100.
    return DmcLoadCounters{*busy, *frequency};
}

std::optional<CpuCounters> parse_cpu_counters(const std::string& text)
{
    std::istringstream stream(text);
    std::string name, token;
    stream >> name;
    if (name != "cpu")
    {
        return std::nullopt;
    }
    std::array<std::uint64_t, 8> values{};
    CpuCounters result;
    for (auto& value : values)
    {
        if (!(stream >> token))
        {
            return std::nullopt;
        }
        const auto parsed = integer(token);
        if (!parsed || !add(result.total, *parsed))
        {
            return std::nullopt;
        }
        value = *parsed;
    }
    // guest and guest_nice are already included in user/nice; never add them twice.
    result.idle = values[3];
    if (!add(result.idle, values[4]))
    {
        return std::nullopt;
    }
    return result;
}

std::optional<ProcessCounters> parse_process_counters(const std::string& text)
{
    const auto open = text.find('('), close = text.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close <= open)
    {
        return std::nullopt;
    }
    std::istringstream prefix(text.substr(0, open));
    std::string pid_text, extra;
    if (!(prefix >> pid_text) || prefix >> extra)
    {
        return std::nullopt;
    }
    const auto pid = integer(pid_text);
    if (!pid || !*pid)
    {
        return std::nullopt;
    }
    std::istringstream stream(text.substr(close + 1));
    std::vector<std::string> fields;
    for (std::string field; fields.size() < 22 && stream >> field;)
    {
        fields.push_back(field);
    }
    if (fields.size() != 22 || fields[0].size() != 1)
    {
        return std::nullopt;
    }
    const auto user = integer(fields[11]), system = integer(fields[12]);
    const auto threads = integer(fields[17]), started = integer(fields[19]),
               rss = integer(fields[21]);
    if (!user || !system || !threads || !started || !rss)
    {
        return std::nullopt;
    }
    auto cpu = *user;
    if (!add(cpu, *system))
    {
        return std::nullopt;
    }
    return ProcessCounters{*pid, *started, cpu, *rss, *threads, fields[0][0]};
}

std::optional<MemoryCounters> parse_memory_counters(const std::string& text)
{
    MemoryCounters result;
    bool total = false;
    std::istringstream stream(text);
    for (std::string line; std::getline(stream, line);)
    {
        std::istringstream item(line);
        std::string key, token, unit, extra;
        if (!(item >> key))
        {
            continue;
        }
        const bool known =
            key == "MemTotal:" || key == "MemAvailable:" || key == "CmaTotal:" || key == "CmaFree:";
        if (!known)
        {
            continue;
        }
        if (!(item >> token >> unit) || unit != "kB" || item >> extra)
        {
            return std::nullopt;
        }
        const auto value = integer(token);
        if (!value || *value > std::numeric_limits<std::uint64_t>::max() / 1024)
        {
            return std::nullopt;
        }
        const auto bytes = *value * 1024;
        if (key == "MemTotal:")
        {
            if (total)
            {
                return std::nullopt;
            }
            total = true;
            result.total_bytes = bytes;
        }
        else
        {
            auto* field = key == "MemAvailable:" ? &result.available_bytes
                          : key == "CmaTotal:"   ? &result.cma_total_bytes
                                                 : &result.cma_free_bytes;
            if (field->has_value())
            {
                return std::nullopt;
            }
            *field = bytes;
        }
    }
    return total && result.total_bytes ? std::optional<MemoryCounters>(result) : std::nullopt;
}

std::optional<double> system_cpu_percent(CpuCounters previous, CpuCounters current)
{
    if (current.total <= previous.total || current.idle < previous.idle)
    {
        return std::nullopt;
    }
    const auto total = current.total - previous.total, idle = current.idle - previous.idle;
    if (idle > total)
    {
        return std::nullopt;
    }
    return 100.0 * static_cast<double>(total - idle) / static_cast<double>(total);
}

std::optional<double> process_cpu_percent(ProcessCounters previous,
                                          ProcessCounters current,
                                          double elapsed_seconds,
                                          std::uint64_t ticks_per_second)
{
    if (previous.pid != current.pid || previous.start_ticks != current.start_ticks
        || current.cpu_ticks < previous.cpu_ticks || !ticks_per_second
        || !std::isfinite(elapsed_seconds) || elapsed_seconds <= 0)
    {
        return std::nullopt;
    }
    return 100.0 * static_cast<double>(current.cpu_ticks - previous.cpu_ticks)
           / static_cast<double>(ticks_per_second) / elapsed_seconds;
}

bool ResourceTrend::add(double seconds, double value)
{
    if (!std::isfinite(seconds) || !std::isfinite(value) || seconds < 0
        || (count_ && seconds <= last_time_))
    {
        return false;
    }
    if (!count_)
    {
        first_time_ = seconds;
        first_value_ = value;
    }
    ++count_;
    const auto dx = seconds - mean_x_, dy = value - mean_y_;
    mean_x_ += dx / static_cast<double>(count_);
    mean_y_ += dy / static_cast<double>(count_);
    xx_ += dx * (seconds - mean_x_);
    xy_ += dx * (value - mean_y_);
    last_time_ = seconds;
    last_value_ = value;
    return true;
}

std::optional<double> ResourceTrend::slope_per_second() const
{
    if (count_ < 6 || last_time_ - first_time_ < 10 || xx_ <= 0)
    {
        return std::nullopt;
    }
    return xy_ / xx_;
}

std::optional<double> ResourceTrend::change() const
{
    if (!slope_per_second())
    {
        return std::nullopt;
    }
    return last_value_ - first_value_;
}
} // namespace rkrobot
