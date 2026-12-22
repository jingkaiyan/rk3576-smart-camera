#include "linux_resource_metrics.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
void require(bool condition)
{
    if (!condition)
    {
        throw std::runtime_error("Linux resource metrics contract failed");
    }
}

std::string stat(const std::string& rss = "5")
{
    std::vector<std::string> fields(22, "0");
    fields[0] = "S";
    fields[11] = "20";
    fields[12] = "10";
    fields[17] = "4";
    fields[19] = "99";
    fields[21] = rss;
    std::string result = "123 (worker (name) with spaces))";
    for (const auto& field : fields)
    {
        result += " " + field;
    }
    return result;
}
} // namespace

int main()
{
    try
    {
        using namespace rkrobot;
        const auto dmc = parse_dmc_load("43@1560000000Hz\n");
        require(dmc && dmc->busy_channel_percent == 43 && dmc->frequency_hz == 1560000000);
        require(parse_dmc_load("0@528000000Hz")->busy_channel_percent == 0);
        require(parse_dmc_load("101@1560000000Hz")->busy_channel_percent == 101);
        for (const auto& invalid : {"",
                                    "43",
                                    "43@0Hz",
                                    "43@156MHz",
                                    "-1@5Hz",
                                    "1@@5Hz",
                                    "1@5Hz extra",
                                    "1@18446744073709551616Hz"})
        {
            require(!parse_dmc_load(invalid));
        }
        const auto cpu = parse_cpu_counters("cpu 1 2 3 4 5 6 7 8 100 200\ncpu0 1 2 3");
        require(cpu && cpu->total == 36 && cpu->idle == 9);
        require(!parse_cpu_counters("cpu0 1 2 3 4 5 6 7 8"));
        require(!parse_cpu_counters("cpu 1 2 3 4"));
        require(!parse_cpu_counters("cpu 18446744073709551615 1 0 0 0 0 0 0"));
        require(system_cpu_percent({100, 40}, {200, 65}) == 75);
        require(!system_cpu_percent({100, 40}, {99, 45}));
        require(!system_cpu_percent({100, 40}, {200, 200}));
        const auto process = parse_process_counters(stat());
        require(process && process->pid == 123 && process->start_ticks == 99
                && process->cpu_ticks == 30 && process->threads == 4 && process->rss_pages == 5);
        require(!parse_process_counters(stat("-1")));
        require(!parse_process_counters("123 (unterminated S 1 2 3"));
        auto current = *process;
        current.cpu_ticks += 200;
        require(process_cpu_percent(*process, current, 1, 100) == 200);
        current.start_ticks++;
        require(!process_cpu_percent(*process, current, 1, 100));
        current = *process;
        current.cpu_ticks--;
        require(!process_cpu_percent(*process, current, 1, 100));
        require(!process_cpu_percent(*process, *process, 0, 100));
        require(!process_cpu_percent(*process, *process, 1, 0));
        const auto memory = parse_memory_counters("MemTotal: 1024 kB\nMemAvailable: 0 kB\n");
        require(memory && memory->total_bytes == 1048576 && memory->available_bytes == 0
                && !memory->cma_free_bytes && !memory->cma_total_bytes);
        require(!parse_memory_counters("MemTotal: 1 MB\n"));
        require(!parse_memory_counters("MemTotal: 18446744073709551615 kB\n"));
        require(!parse_memory_counters("MemTotal: 1 kB\nCmaFree: 0 kB\nCmaFree: 1 kB\n"));
        ResourceTrend trend;
        require(!trend.slope_per_second());
        for (unsigned index = 0; index < 5; ++index)
        {
            require(trend.add(index * 2, index * 2048));
        }
        require(!trend.slope_per_second());
        require(trend.add(10, 10240));
        require(trend.slope_per_second() && std::abs(*trend.slope_per_second() - 1024) < 1e-6);
        require(trend.change() == 10240);
        require(!trend.add(10, 20000) && !trend.add(-1, 0) && trend.samples() == 6);
        std::cout << "Resource metrics: counter units, PID reuse, missing CMA and bounded trends "
                     "passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
