#include "linux_resource_metrics.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <unistd.h>

namespace
{
using Clock = std::chrono::steady_clock;
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

std::optional<std::string> read(const std::filesystem::path& path)
{
    std::ifstream file(path);
    if (!file)
    {
        return std::nullopt;
    }
    std::string value(65536, '\0');
    file.read(value.data(), static_cast<std::streamsize>(value.size()));
    if (file.gcount() == static_cast<std::streamsize>(value.size()))
    {
        return std::nullopt;
    }
    value.resize(static_cast<std::size_t>(file.gcount()));
    return value;
}

std::string trimmed(std::string text)
{
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
    {
        text.pop_back();
    }
    return text;
}

std::optional<std::int64_t> scalar(const std::filesystem::path& path)
{
    const auto text = read(path);
    if (!text)
    {
        return std::nullopt;
    }
    const auto value = trimmed(*text);
    std::int64_t number{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
    {
        return std::nullopt;
    }
    return number;
}

std::uint64_t argument(const char* text)
{
    const std::string value(text);
    std::uint64_t result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
    {
        throw std::invalid_argument("Expected unsigned integer");
    }
    return result;
}

std::string quoted(const std::string& value)
{
    std::ostringstream output;
    output << '"';
    for (const unsigned char character : value)
    {
        if (character == '"' || character == '\\')
        {
            output << '\\' << character;
        }
        else if (character < 32 || character >= 127)
        {
            output << "\\u00" << std::hex << std::setw(2) << std::setfill('0')
                   << unsigned(character) << std::dec;
        }
        else
        {
            output << character;
        }
    }
    return output.str() + '"';
}

template <class T> void optional(const std::optional<T>& value)
{
    if (value)
    {
        std::cout << *value;
    }
    else
    {
        std::cout << "null";
    }
}

std::optional<rkrobot::ProcessCounters> process(std::uint64_t pid)
{
    const auto text = read("/proc/" + std::to_string(pid) + "/stat");
    if (!text)
    {
        return std::nullopt;
    }
    const auto value = rkrobot::parse_process_counters(*text);
    return value && value->pid == pid ? value : std::nullopt;
}

std::optional<std::uint64_t> descriptors(std::uint64_t pid)
{
    std::error_code error;
    std::filesystem::directory_iterator cursor("/proc/" + std::to_string(pid) + "/fd", error), end;
    if (error)
    {
        return std::nullopt;
    }
    std::uint64_t count = 0;
    for (; cursor != end; cursor.increment(error))
    {
        if (error)
        {
            return std::nullopt;
        }
        ++count;
    }
    return error ? std::nullopt : std::optional<std::uint64_t>(count);
}

struct ProcessState
{
    rkrobot::ProcessCounters original, previous;
    double previous_time{};
    bool valid{true}, sampled{};
    std::uint64_t rss_peak{}, thread_peak{};
    std::optional<std::uint64_t> fd_peak, first_fd, last_fd, first_threads, last_threads;
    rkrobot::ResourceTrend rss;
};

struct Sensor
{
    std::string name;
    std::optional<std::int64_t> value;
};

std::vector<Sensor>
sensors(const char* root, const char* prefix, const char* value_file, bool thermal)
{
    std::vector<Sensor> result;
    std::error_code error;
    std::filesystem::directory_iterator cursor(root, error), end;
    if (error)
    {
        return result;
    }
    for (; cursor != end && result.size() < 16; cursor.increment(error))
    {
        if (error)
        {
            break;
        }
        const auto name = cursor->path().filename().string();
        if (name.rfind(prefix, 0) != 0)
        {
            continue;
        }
        const auto type = thermal ? read(cursor->path() / "type") : std::nullopt;
        auto value = scalar(cursor->path() / value_file);
        if (value
            && ((thermal && (*value < -100000 || *value > 250000)) || (!thermal && *value < 0)))
        {
            value.reset();
        }
        result.push_back({type ? trimmed(*type).substr(0, 64) : name, value});
    }
    std::sort(result.begin(),
              result.end(),
              [](const auto& left, const auto& right)
              {
                  return left.name < right.name;
              });
    return result;
}

void print_sensors(const std::vector<Sensor>& values)
{
    std::cout << '[';
    bool comma = false;
    for (const auto& sensor : values)
    {
        if (comma)
        {
            std::cout << ',';
        }
        comma = true;
        std::cout << "{\"name\":" << quoted(sensor.name) << ",\"value\":";
        optional(sensor.value);
        std::cout << '}';
    }
    std::cout << ']';
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        std::uint64_t seconds = 60, interval = 1000, warmup = 10;
        std::vector<std::uint64_t> pids;
        for (int index = 1; index < argc; ++index)
        {
            const std::string name = argv[index];
            if (++index >= argc)
            {
                throw std::invalid_argument("Missing option value");
            }
            const auto value = argument(argv[index]);
            if (name == "--pid")
            {
                pids.push_back(value);
            }
            else if (name == "--duration-seconds")
            {
                seconds = value;
            }
            else if (name == "--interval-ms")
            {
                interval = value;
            }
            else if (name == "--warmup-seconds")
            {
                warmup = value;
            }
            else
            {
                throw std::invalid_argument("Unknown option");
            }
        }
        std::sort(pids.begin(), pids.end());
        if (pids.empty() || pids.size() > 8 || pids.front() == 0 || pids.back() > 2147483647
            || std::adjacent_find(pids.begin(), pids.end()) != pids.end() || seconds < 1
            || seconds > 86400 || interval < 1000 || interval > 60000 || warmup >= seconds
            || seconds * 1000 / interval + 2 > 20000)
        {
            throw std::invalid_argument("Invalid targets, duration, warmup or sample budget");
        }
        const auto ticks = sysconf(_SC_CLK_TCK), page_size = sysconf(_SC_PAGESIZE),
                   cpus = sysconf(_SC_NPROCESSORS_ONLN);
        if (ticks <= 0 || page_size <= 0 || cpus <= 0)
        {
            throw std::runtime_error("Cannot query Linux counter units");
        }
        std::vector<ProcessState> targets;
        for (const auto pid : pids)
        {
            const auto value = process(pid);
            if (!value || value->state == 'Z')
            {
                throw std::runtime_error("Target process not readable/alive");
            }
            ProcessState target{};
            target.original = target.previous = *value;
            targets.push_back(target);
        }
        const auto boot = read("/proc/sys/kernel/random/boot_id");
        std::cout << std::setprecision(10)
                  << "{\"type\":\"header\",\"schema\":1,\"clock_hz\":" << ticks
                  << ",\"page_bytes\":" << page_size << ",\"online_cpus\":" << cpus
                  << ",\"boot_id\":" << quoted(boot ? trimmed(*boot) : "unavailable") << "}\n";
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        const auto start = Clock::now(), deadline = start + std::chrono::seconds(seconds);
        std::optional<rkrobot::CpuCounters> previous_cpu;
        std::optional<std::uint64_t> min_available, min_cma;
        std::optional<double> peak_cpu;
        std::uint64_t samples = 0, errors = 0;
        while (!interrupted)
        {
            const auto now = Clock::now();
            const double elapsed = std::chrono::duration<double>(now - start).count();
            const auto cpu_text = read("/proc/stat"), mem_text = read("/proc/meminfo");
            const auto cpu = cpu_text ? rkrobot::parse_cpu_counters(*cpu_text) : std::nullopt;
            const auto memory = mem_text ? rkrobot::parse_memory_counters(*mem_text) : std::nullopt;
            const auto load = cpu && previous_cpu ? rkrobot::system_cpu_percent(*previous_cpu, *cpu)
                                                  : std::nullopt;
            if (!cpu || !memory || (previous_cpu && !load))
            {
                ++errors;
            }
            if (cpu)
            {
                previous_cpu = cpu;
            }
            if (load)
            {
                peak_cpu = std::max(peak_cpu.value_or(0), *load);
            }
            if (memory && memory->available_bytes)
            {
                min_available = std::min(min_available.value_or(*memory->available_bytes),
                                         *memory->available_bytes);
            }
            if (memory && memory->cma_free_bytes)
            {
                min_cma =
                    std::min(min_cma.value_or(*memory->cma_free_bytes), *memory->cma_free_bytes);
            }
            std::cout << "{\"type\":\"sample\",\"elapsed_seconds\":" << elapsed
                      << ",\"system_cpu_percent\":";
            optional(load);
            std::cout << ",\"mem_available_bytes\":";
            optional(memory ? memory->available_bytes : std::nullopt);
            std::cout << ",\"cma_total_bytes\":";
            optional(memory ? memory->cma_total_bytes : std::nullopt);
            std::cout << ",\"cma_free_bytes\":";
            optional(memory ? memory->cma_free_bytes : std::nullopt);
            std::cout << ",\"processes\":[";
            bool comma = false;
            for (auto& target : targets)
            {
                if (comma)
                {
                    std::cout << ',';
                }
                comma = true;
                std::cout << "{\"pid\":" << target.original.pid;
                const auto value = target.valid ? process(target.original.pid) : std::nullopt;
                if (!value || value->start_ticks != target.original.start_ticks
                    || value->state == 'Z'
                    || value->rss_pages > std::numeric_limits<std::uint64_t>::max()
                                              / static_cast<std::uint64_t>(page_size))
                {
                    target.valid = false;
                    std::cout << ",\"identity_intact\":false}";
                    continue;
                }
                const auto used =
                    target.sampled ? rkrobot::process_cpu_percent(target.previous,
                                                                  *value,
                                                                  elapsed - target.previous_time,
                                                                  static_cast<std::uint64_t>(ticks))
                                   : std::nullopt;
                if (target.sampled && !used)
                {
                    ++errors;
                }
                const auto rss = value->rss_pages * static_cast<std::uint64_t>(page_size);
                const auto fds = descriptors(value->pid);
                target.rss_peak = std::max(target.rss_peak, rss);
                target.thread_peak = std::max(target.thread_peak, value->threads);
                if (fds)
                {
                    target.fd_peak = std::max(target.fd_peak.value_or(0), *fds);
                }
                if (elapsed >= warmup)
                {
                    if (!target.rss.add(elapsed, static_cast<double>(rss)))
                    {
                        ++errors;
                    }
                    if (fds)
                    {
                        if (!target.first_fd)
                        {
                            target.first_fd = fds;
                        }
                        target.last_fd = fds;
                    }
                    if (!target.first_threads)
                    {
                        target.first_threads = value->threads;
                    }
                    target.last_threads = value->threads;
                }
                target.previous = *value;
                target.previous_time = elapsed;
                target.sampled = true;
                std::cout << ",\"identity_intact\":true,\"cpu_one_core_percent\":";
                optional(used);
                std::cout << ",\"rss_bytes\":" << rss << ",\"threads\":" << value->threads
                          << ",\"fds\":";
                optional(fds);
                std::cout << '}';
            }
            std::cout << "],\"thermal_millicelsius\":";
            print_sensors(sensors("/sys/class/thermal", "thermal_zone", "temp", true));
            std::cout << ",\"cpufreq_khz\":";
            print_sensors(
                sensors("/sys/devices/system/cpu/cpufreq", "policy", "scaling_cur_freq", false));
            std::cout << ",\"devfreq_hz\":";
            print_sensors(sensors("/sys/class/devfreq", "", "cur_freq", false));
            // At most once per existing >=1s sample. Reading load refreshes DFI statistics;
            // the vendor sysfs implementation reports the preceding statistics window.
            const auto dmc_text = read("/sys/class/devfreq/dmc/load");
            const auto dmc = dmc_text ? rkrobot::parse_dmc_load(*dmc_text) : std::nullopt;
            std::cout << ",\"dmc_load\":";
            if (dmc)
            {
                std::cout << "{\"busy_channel_percent\":" << dmc->busy_channel_percent
                          << ",\"frequency_hz\":" << dmc->frequency_hz << '}';
            }
            else
            {
                std::cout << "null";
            }
            std::cout << "}\n" << std::flush;
            if (!std::cout)
            {
                throw std::runtime_error("Resource output failed");
            }
            ++samples;
            if (now >= deadline)
            {
                break;
            }
            const auto next =
                std::min(deadline, Clock::now() + std::chrono::milliseconds(interval));
            while (!interrupted && Clock::now() < next)
            {
                std::this_thread::sleep_until(
                    std::min(next, Clock::now() + std::chrono::milliseconds(100)));
            }
        }
        bool valid = !interrupted && errors == 0;
        std::cout << "{\"type\":\"summary\",\"completed\":" << (interrupted ? "false" : "true")
                  << ",\"samples\":" << samples << ",\"read_errors\":" << errors
                  << ",\"peak_system_cpu_percent\":";
        optional(peak_cpu);
        std::cout << ",\"min_mem_available_bytes\":";
        optional(min_available);
        std::cout << ",\"min_cma_free_bytes\":";
        optional(min_cma);
        std::cout << ",\"processes\":[";
        bool comma = false;
        for (const auto& target : targets)
        {
            valid = valid && target.valid;
            if (comma)
            {
                std::cout << ',';
            }
            comma = true;
            std::cout << "{\"pid\":" << target.original.pid
                      << ",\"start_ticks\":" << target.original.start_ticks
                      << ",\"identity_intact\":" << (target.valid ? "true" : "false")
                      << ",\"rss_peak_bytes\":" << target.rss_peak
                      << ",\"thread_peak\":" << target.thread_peak << ",\"fd_peak\":";
            optional(target.fd_peak);
            std::cout << ",\"warm_rss_change_bytes\":";
            optional(target.rss.change());
            std::cout << ",\"warm_rss_slope_bytes_per_second\":";
            optional(target.rss.slope_per_second());
            std::cout << ",\"warm_fd_first\":";
            optional(target.first_fd);
            std::cout << ",\"warm_fd_last\":";
            optional(target.last_fd);
            std::cout << ",\"warm_threads_first\":";
            optional(target.first_threads);
            std::cout << ",\"warm_threads_last\":";
            optional(target.last_threads);
            std::cout << '}';
        }
        std::cout << "],\"valid\":" << (valid ? "true" : "false") << "}\n" << std::flush;
        return valid && std::cout ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
