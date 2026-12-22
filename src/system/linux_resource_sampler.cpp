#include "resource_governor.hpp"
#include "linux_resource_metrics.hpp"
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <limits>

namespace rkrobot
{
namespace
{
std::optional<std::string> read_file(const std::filesystem::path& path, std::size_t limit = 1024)
{
    std::ifstream file(path);
    if (!file)
    {
        return std::nullopt;
    }
    std::string text(limit + 1, '\0');
    file.read(text.data(), text.size());
    if (file.gcount() > static_cast<std::streamsize>(limit))
    {
        return std::nullopt;
    }
    text.resize(file.gcount());
    while (!text.empty() && (text.back() == '\n' || text.back() == ' '))
    {
        text.pop_back();
    }
    return text;
}

template <typename Integer> std::optional<Integer> number(const std::filesystem::path& path)
{
    const auto text = read_file(path);
    if (!text || text->empty())
    {
        return std::nullopt;
    }
    Integer value{};
    const auto parsed = std::from_chars(text->data(), text->data() + text->size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text->data() + text->size())
    {
        return std::nullopt;
    }
    return value;
}

std::vector<std::filesystem::path> entries(const char* root, const char* prefix)
{
    std::vector<std::filesystem::path> result;
    std::error_code error;
    for (std::filesystem::directory_iterator it(root, error), end;
         !error && it != end && result.size() < 64;
         it.increment(error))
    {
        if (it->path().filename().string().rfind(prefix, 0) == 0)
        {
            result.push_back(it->path());
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}
} // namespace

ResourceSample LinuxResourceSampler::read()
{
    ResourceSample sample;
    const auto memory =
        rkrobot::parse_memory_counters(read_file("/proc/meminfo", 65536).value_or(""));
    const auto cpu = rkrobot::parse_cpu_counters(read_file("/proc/stat", 65536).value_or(""));
    if (memory && memory->available_bytes && cpu)
    {
        sample.valid = true;
        sample.total_bytes = memory->total_bytes;
        sample.available_bytes = *memory->available_bytes;
        sample.cma_free_bytes = memory->cma_free_bytes;
        if (cpu_total_ && cpu_idle_)
        {
            sample.cpu_percent = system_cpu_percent({*cpu_total_, *cpu_idle_}, *cpu);
        }
        cpu_total_ = cpu->total;
        cpu_idle_ = cpu->idle;
    }
    for (const auto& path : entries("/sys/class/thermal", "thermal_zone"))
    {
        const auto temperature = number<int>(path / "temp");
        if (!temperature || *temperature < -40000 || *temperature > 150000)
        {
            sample.valid = false;
            continue;
        }
        sample.temperature_millicelsius =
            std::max(sample.temperature_millicelsius.value_or(-40000), *temperature);
    }
    cpufreq_.clear();
    for (const auto& path : entries("/sys/devices/system/cpu/cpufreq", "policy"))
    {
        cpufreq_.push_back({path.filename().string(),
                            read_file(path / "related_cpus").value_or(""),
                            read_file(path / "scaling_governor").value_or(""),
                            number<std::uint64_t>(path / "scaling_cur_freq"),
                            number<std::uint64_t>(path / "scaling_min_freq"),
                            number<std::uint64_t>(path / "scaling_max_freq")});
    }
    devfreq_.clear();
    for (const auto& path : entries("/sys/class/devfreq", ""))
    {
        devfreq_.push_back({path.filename().string(), number<std::uint64_t>(path / "cur_freq")});
    }
    idle_ = {};
    online_ = read_file("/sys/devices/system/cpu/online").value_or("");
    for (const auto& cpu_path : entries("/sys/devices/system/cpu", "cpu"))
    {
        // Entries such as cpufreq/cpuidle are not logical CPUs.
        const auto label = cpu_path.filename().string();
        if (label.size() <= 3
            || !std::all_of(label.begin() + 3,
                            label.end(),
                            [](char c)
                            {
                                return c >= '0' && c <= '9';
                            }))
        {
            continue;
        }
        for (const auto& state : entries((cpu_path / "cpuidle").c_str(), "state"))
        {
            const auto usage = number<std::uint64_t>(state / "usage");
            const auto time = number<std::uint64_t>(state / "time");
            if (usage && time && *usage <= UINT64_MAX - idle_.usage
                && *time <= UINT64_MAX - idle_.time_us)
            {
                ++idle_.states;
                idle_.usage += *usage;
                idle_.time_us += *time;
            }
        }
    }
    return sample;
}
} // namespace rkrobot
