#include "network_rate.hpp"
#include <iostream>
#include <stdexcept>

void require(bool condition, const char* reason)
{
    if (!condition)
    {
        throw std::runtime_error(reason);
    }
}

int main()
{
    try
    {
        using namespace std::chrono_literals;
        using rkrobot::NetworkRate;
        NetworkRate uhd(24000000);
        require(uhd.bitrate() == 24000000, "4K60 ceiling rejected");
        try
        {
            NetworkRate oversized(24000001);
            throw std::runtime_error("Oversized bitrate accepted");
        }
        catch (const std::invalid_argument&)
        {
        }
        NetworkRate rate;
        NetworkRate::Time now{};
        rkrobot::StreamNetworkSnapshot sample;
        sample.queue_time_ns = 250000000;
        require(!rate.observe(sample, true, now), "One keyframe burst changed bitrate");
        require(rate.observe(sample, true, now + 1s) == 2800000,
                "Sustained queue pressure ignored");
        require(!rate.observe(sample, true, now + 2s), "Cooldown ignored");
        require(rate.failed(now + 3s) == 1400000, "Failure did not reduce bitrate");
        sample = {};
        require(!rate.observe(sample, true, now + 4s), "Immediate recovery raised bitrate");
        require(rate.observe(sample, true, now + 24s) == 1750000, "Healthy recovery not gradual");
        rate.observe(sample, false, now + 25s);
        require(!rate.observe(sample, true, now + 26s), "Offline time counted as healthy");
        for (int i = 0; i < 20; ++i)
        {
            rate.failed(now + 30s);
        }
        require(rate.bitrate() == 500000, "Bitrate floor broken");
        rate.new_attempt();
        sample.srt_statistics = true;
        sample.dropped = 100;
        require(!rate.observe(sample, true, now + 31s), "Old counters polluted a new attempt");
        NetworkRate link(14000000);
        sample.dropped = 0;
        link.observe(sample, true, now);
        sample.bytes = 1000000;
        sample.retransmissions = 70;
        require(!link.observe(sample, true, now + 1s), "Transient retry burst");
        sample.bytes *= 2;
        sample.retransmissions *= 2;
        require(link.observe(sample, true, now + 2s) == 9800000, "Retry pressure ignored");
        sample = {};
        sample.srt_statistics = true;
        require(!link.observe(sample, true, now + 5s), "Counter reset caused pressure");
        require(link.observe(sample, true, now + 15s) == 12250000, "UHD recovery broken");
        NetworkRate drops;
        sample.dropped = 0;
        drops.observe(sample, true, now);
        sample.dropped = 1;
        drops.observe(sample, true, now + 1s);
        sample.dropped = 2;
        require(drops.observe(sample, true, now + 2s) == 2800000, "SRT late drops ignored");
        for (int i = 0; i < 30; ++i)
        {
            drops.observe({}, true, now + 30s + 21s * i);
        }
        require(drops.bitrate() == 4000000, "Recovery ceiling broken");
        std::cout << "PASS: pressure hysteresis, cooldown, bitrate floor/ceiling, recovery, epoch "
                     "counters\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
