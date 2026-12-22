#include "resource_governor.hpp"
#include <cassert>
#include <iostream>
#include <limits>

using namespace rkrobot;
using namespace std::chrono;

int main()
{
    constexpr std::uint64_t mib = 1024 * 1024;
    const auto start = ResourceClock::now();
    ResourceSample normal{true, 4096 * mib, 2048 * mib, 256 * mib, 10.0, 40000};
    ResourceGovernor governor;
    assert(!governor.decision(start).admit_new);
    governor.observe(normal, start);
    assert(governor.decision(start).admit_new);
    assert(governor.decision(start).mode == ResourceMode::IdleListen);
    assert(governor.decision(start, {true}).mode == ResourceMode::Observe);
    assert(governor.decision(start, {true, true}).mode == ResourceMode::Telepresence);
    auto pressure = normal;
    pressure.cpu_percent = 95;
    governor.observe(pressure, start + seconds(1));
    assert(governor.decision(start + seconds(1)).admit_new);
    governor.observe(pressure, start + milliseconds(1100));
    assert(governor.decision(start + milliseconds(1100)).admit_new);
    governor.observe(pressure, start + seconds(2));
    assert(governor.decision(start + seconds(2)).pressure == ResourcePressure::Constrained);
    assert(!governor.decision(start + seconds(2)).admit_new);
    for (int index = 3; index < 7; ++index)
    {
        governor.observe(normal, start + seconds(index));
        assert(!governor.decision(start + seconds(index)).admit_new);
    }
    governor.observe(normal, start + seconds(7));
    assert(governor.decision(start + seconds(7)).admit_new);
    pressure = normal;
    pressure.available_bytes = 128 * mib;
    governor.observe(pressure, start + seconds(8));
    assert(governor.decision(start + seconds(8)).pressure == ResourcePressure::Critical);
    pressure = normal;
    pressure.temperature_millicelsius = 95000;
    governor.observe(pressure, start + seconds(9));
    assert(governor.decision(start + seconds(9)).pressure == ResourcePressure::Critical);
    assert(std::string(governor.decision(start + seconds(9)).reason) == "CriticalTemperature");
    pressure.cpu_percent = std::numeric_limits<double>::quiet_NaN();
    governor.observe(pressure, start + seconds(10));
    assert(governor.decision(start + seconds(12)).pressure == ResourcePressure::Unavailable);
    for (int index = 13; index < 17; ++index)
    {
        governor.observe(normal, start + seconds(index));
        assert(!governor.decision(start + seconds(index)).admit_new);
    }
    governor.observe(normal, start + seconds(17));
    assert(governor.decision(start + seconds(17)).admit_new);
    assert(!governor.decision(start).admit_new); // Rewound clock is not fresh data.
    std::cout << "PASS: modes, sustained load, critical memory/temperature, hysteresis, "
                 "invalid samples, stale data and clock reversal\n";
}
