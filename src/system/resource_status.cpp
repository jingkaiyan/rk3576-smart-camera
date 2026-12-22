#include "resource_governor.hpp"
#include <charconv>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
template <typename Value> void optional(std::optional<Value> value)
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
} // namespace

int main(int argc, char** argv)
{
    try
    {
        unsigned seconds = 3;
        const bool admission = argc == 2 && std::string(argv[1]) == "--admit";
        bool admitted = false;
        if (argc > 2)
        {
            throw std::invalid_argument("usage: resource_status [--admit | 1..30 seconds]");
        }
        if (admission)
        {
            seconds = 2;
        }
        else if (argc == 2)
        {
            const std::string value(argv[1]);
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), seconds);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || seconds < 1
                || seconds > 30)
            {
                throw std::invalid_argument("invalid duration");
            }
        }
        rkrobot::LinuxResourceSampler reader;
        rkrobot::ResourceGovernor governor;
        bool valid = true;
        for (unsigned index = 0; index < seconds; ++index)
        {
            const auto started = rkrobot::ResourceClock::now();
            const auto sample = reader.read();
            governor.observe(sample, started);
            const auto now = rkrobot::ResourceClock::now();
            const auto decision = governor.decision(now);
            valid = valid && sample.valid;
            admitted = decision.admit_new;
            std::cout
                << "{\"valid\":" << (sample.valid ? "true" : "false")
                << ",\"online_cpus\":" << std::quoted(reader.online()) << ",\"read_us\":"
                << std::chrono::duration_cast<std::chrono::microseconds>(now - started).count()
                << ",\"available_bytes\":" << sample.available_bytes << ",\"cpu_percent\":";
            optional(sample.cpu_percent);
            std::cout << ",\"temperature_mc\":";
            optional(sample.temperature_millicelsius);
            std::cout << ",\"cma_free_bytes\":";
            optional(sample.cma_free_bytes);
            std::cout << ",\"pressure\":" << std::quoted(rkrobot::name(decision.pressure))
                      << ",\"cpufreq\":[";
            bool first = true;
            for (const auto& policy : reader.cpufreq())
            {
                if (!first)
                {
                    std::cout << ',';
                }
                first = false;
                std::cout << "{\"policy\":" << std::quoted(policy.policy)
                          << ",\"cpus\":" << std::quoted(policy.related_cpus)
                          << ",\"governor\":" << std::quoted(policy.governor) << ",\"min_khz\":";
                optional(policy.minimum_khz);
                std::cout << ",\"max_khz\":";
                optional(policy.maximum_khz);
                std::cout << ",\"current_khz\":";
                optional(policy.current_khz);
                std::cout << '}';
            }
            std::cout << "],\"devfreq\":[";
            first = true;
            for (const auto& device : reader.devfreq())
            {
                if (!first)
                {
                    std::cout << ',';
                }
                first = false;
                std::cout << "{\"device\":" << std::quoted(device.device) << ",\"current_hz\":";
                optional(device.current_hz);
                std::cout << '}';
            }
            std::cout << "],\"cpuidle\":{\"states\":" << reader.idle().states
                      << ",\"usage\":" << reader.idle().usage
                      << ",\"time_us\":" << reader.idle().time_us << "}}" << std::endl;
            if (index + 1 < seconds)
            {
                std::this_thread::sleep_until(started + std::chrono::seconds(1));
            }
        }
        if (admission && !admitted)
            return 3;
        return valid ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
