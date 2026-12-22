#pragma once
#include <chrono>
#include <cstdint>
#include <optional>

namespace rkrobot
{
struct StreamNetworkSnapshot
{
    std::uint64_t queue_bytes{}, queue_time_ns{}, bytes{}, retransmissions{}, lost{}, dropped{};
    double rtt_ms{}, bandwidth_mbps{};
    bool srt_statistics{};
};

// One instance belongs to one independent publishing encoder. It never changes
// a recording encoder or silently drops compressed access units.
class NetworkRate
{
  public:
    using Time = std::chrono::steady_clock::time_point;
    explicit NetworkRate(unsigned initial = 4000000, unsigned minimum = 500000);
    std::optional<unsigned> observe(const StreamNetworkSnapshot&, bool progressing, Time);
    unsigned failed(Time);
    void new_attempt();

    unsigned bitrate() const
    {
        return bitrate_;
    }

  private:
    unsigned ceiling_, minimum_, bitrate_;
    std::optional<Time> pressure_, healthy_, changed_;
    std::uint64_t previous_drops_{}, previous_bytes_{}, previous_retransmissions_{};
    bool sampled_{};
};
} // namespace rkrobot
