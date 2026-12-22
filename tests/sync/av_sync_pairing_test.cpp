#include "av_sync_pairing.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
void require(bool value, const char* reason)
{
    if (!value)
    {
        throw std::runtime_error(reason);
    }
}

std::vector<rkrobot::AvEventPair> fixture(std::int64_t offset)
{
    std::vector<rkrobot::AvEventPair> events;
    for (const auto start : {1000000000LL, 3170000000LL, 5830000000LL})
    {
        events.push_back({{start, start + 16666667}, {start + offset, start + offset + 1000000}});
    }
    return events;
}
} // namespace

int main()
{
    try
    {
        using rkrobot::measure_av_event_pairs;
        require(!measure_av_event_pairs({}).measured, "Silence cannot pass synchronization");
        auto events = fixture(20000000);
        auto result = measure_av_event_pairs(events);
        require(result.measured && result.passed && result.audio_minus_video.size() == 3,
                "Irregularly spaced physical events must be supported");
        require(std::abs(result.audio_minus_video[0].earliest_ms - 3.333333) < 0.000001
                    && std::abs(result.audio_minus_video[0].latest_ms - 21.0) < 0.000001,
                "Video frame uncertainty was discarded");
        result = measure_av_event_pairs(fixture(-70000000));
        require(result.measured && !result.passed && *result.median_offset_ms < 0,
                "Early audio must retain its negative sign and fail tolerance");
        result = measure_av_event_pairs(fixture(100000000));
        require(result.measured && !result.passed && *result.median_offset_ms > 0,
                "Late audio must retain its positive sign and fail tolerance");
        result = measure_av_event_pairs(fixture(55000000), 0, 50);
        require(!result.passed && *result.median_offset_ms < 50,
                "The entire uncertainty interval must pass, not its average");
        events = fixture(20000000);
        events[1].audio.latest_ns += 150000000;
        require(!measure_av_event_pairs(events).measured,
                "Broad ambiguous annotations were accepted");
        events = fixture(20000000);
        events[1] = events[0];
        require(!measure_av_event_pairs(events).measured, "A repeated event was counted twice");
        events = fixture(20000000);
        events[1].video.latest_ns = 0;
        require(!measure_av_event_pairs(events).measured, "Reversed video interval was accepted");
        events = fixture(20000000);
        events[0].audio.earliest_ns = -1;
        require(!measure_av_event_pairs(events).measured, "Negative event timestamp was accepted");
        require(
            !measure_av_event_pairs(fixture(0), 0, -1).measured
                && !measure_av_event_pairs(fixture(0), 0, std::numeric_limits<double>::infinity())
                        .measured
                && !measure_av_event_pairs(fixture(0), std::numeric_limits<double>::quiet_NaN())
                        .measured,
            "Invalid measurement settings were accepted");
        require(measure_av_event_pairs(fixture(49000000)).passed,
                "Tolerance boundary must be inclusive");
        require(!measure_av_event_pairs(fixture(49000001)).passed,
                "Interval beyond tolerance was rounded into a pass");
        events.clear();
        const auto large_clock = std::numeric_limits<std::int64_t>::max() - 10000000000LL;
        for (const auto step : {0LL, 1000000000LL, 3000000000LL})
        {
            const auto t = large_clock + step;
            events.push_back({{t, t + 16}, {t + 70, t + 71}});
        }
        result = measure_av_event_pairs(events, 0, 0.000050);
        require(result.measured && !result.passed && *result.maximum_error_ms > 0.000070,
                "Large absolute timestamps lost nanosecond differences through cancellation");
        auto fewer = fixture(0);
        fewer.pop_back();
        require(!measure_av_event_pairs(fewer).measured, "Incomplete event set was accepted");
        std::cout << "physical A/V event interval contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
