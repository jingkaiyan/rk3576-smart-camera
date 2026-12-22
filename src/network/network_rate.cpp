#include "network_rate.hpp"
#include <algorithm>
#include <stdexcept>

namespace rkrobot
{
using namespace std::chrono_literals;

NetworkRate::NetworkRate(unsigned initial, unsigned minimum)
    : ceiling_(initial),
      minimum_(minimum),
      bitrate_(initial)
{
    if (minimum < 100000 || initial < minimum || initial > 24000000)
    {
        throw std::invalid_argument("Invalid publishing bitrate range");
    }
}

void NetworkRate::new_attempt()
{
    sampled_ = false;
    pressure_.reset();
    healthy_.reset();
}

unsigned NetworkRate::failed(Time now)
{
    bitrate_ = std::max(minimum_, bitrate_ / 2);
    changed_ = now;
    new_attempt();
    return bitrate_;
}

std::optional<unsigned>
NetworkRate::observe(const StreamNetworkSnapshot& sample, bool progressing, Time now)
{
    const bool dropping = sampled_ && sample.srt_statistics && sample.dropped > previous_drops_;
    const bool continuous = sampled_ && sample.srt_statistics && sample.bytes > previous_bytes_
                            && sample.retransmissions >= previous_retransmissions_;
    const auto bytes = continuous ? sample.bytes - previous_bytes_ : 0;
    const double retry_fraction = bytes > 32000
        ? (sample.retransmissions - previous_retransmissions_) * 1316.0 / bytes : 0;
    previous_bytes_ = sample.bytes;
    previous_retransmissions_ = sample.retransmissions;
    previous_drops_ = sample.dropped;
    sampled_ = true;
    const bool pressure = sample.queue_time_ns >= 200000000 || dropping || retry_fraction > .065;
    const bool cooldown = changed_ && now - *changed_ < 3s;
    if (pressure)
    {
        healthy_.reset();
        if (!pressure_)
        {
            pressure_ = now;
        }
        if (!cooldown && now - *pressure_ >= 1s && bitrate_ > minimum_)
        {
            bitrate_ = std::max(minimum_, bitrate_ * 7 / 10);
            changed_ = now;
            pressure_.reset();
            return bitrate_;
        }
    }
    else
    {
        pressure_.reset();
        if (!progressing || retry_fraction > .025 || sample.queue_time_ns >= 50000000)
        {
            healthy_.reset();
            return {};
        }
        if (!healthy_)
        {
            healthy_ = now;
        }
        const bool wide = ceiling_ >= 10000000;
        if (!cooldown && now - *healthy_ >= (wide ? 10s : 20s) && bitrate_ < ceiling_)
        {
            // A percentage-only ramp can strand UHD streams near the floor for minutes.
            const unsigned step = wide ? std::max(1000000U, bitrate_ / 4) : bitrate_ / 4;
            bitrate_ = std::min(ceiling_, bitrate_ + step);
            changed_ = now;
            healthy_ = now;
            return bitrate_;
        }
    }
    return {};
}
} // namespace rkrobot
