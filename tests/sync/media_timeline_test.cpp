#include "media_timeline.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}
} // namespace

int main()
{
    try
    {
        rkrobot::MediaTimeline timeline;
        require(!timeline.snapshot().relative_offset_ms, "empty timeline has no offset");
        constexpr std::int64_t epoch = 1000000000000000LL;
        for (std::int64_t frame = 0; frame <= 1500; ++frame)
        {
            const auto t = frame * 20000000;
            const auto jitter = frame % 2 ? 1000000 : -1000000;
            timeline.observe(false, t + t / 4000, epoch + t + jitter, frame == 0);
            timeline.observe(true, t + 80000000, epoch + t, frame == 0);
            if (frame == 100)
            {
                require(!timeline.snapshot().video.rate_error_ppm,
                        "short windows must not report clock rate");
            }
        }
        auto state = timeline.snapshot();
        require(state.video.rate_error_ppm && std::abs(*state.video.rate_error_ppm - 250) < 10,
                "known rate error must survive bounded delivery jitter");
        require(state.audio.rate_error_ppm && std::abs(*state.audio.rate_error_ppm) < 0.01,
                "matching media/delivery clocks must have zero rate error");
        require(state.relative_offset_ms && std::abs(*state.relative_offset_ms + 71.5) < 0.001,
                "relative offset must compensate asynchronous delivery observations");
        timeline.observe(false, 1, epoch + 31000000000LL, false);
        state = timeline.snapshot();
        require(state.video.regressions == 1 && !state.video.rate_error_ppm,
                "backward timestamps must invalidate the regression window");
        require(!state.relative_offset_ms, "stale opposite track must not yield an offset");
        timeline.observe(false, 0, epoch + 32000000000LL, true);
        state = timeline.snapshot();
        require(state.video.regressions == 1 && state.video.discontinuities == 2,
                "declared discontinuity must not count as an undeclared regression");
        timeline.observe(false, std::nullopt, epoch + 33000000000LL, false);
        require(timeline.snapshot().video.invalid_pts == 1
                    && !timeline.snapshot().video.latest_pts_ns,
                "missing timestamps must be counted without fabricating a value");
        std::cout << "Media timeline contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
