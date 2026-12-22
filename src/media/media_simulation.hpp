#pragma once
#include "media_control.hpp"
#include <memory>

namespace rkrobot
{
enum class SimulationFault
{
    None,
    StreamError,
    BadCaps
};

struct MediaStats
{
    std::uint64_t video_buffers{}, audio_buffers{}, video_pts_errors{}, audio_pts_errors{};
    bool video_caps{}, audio_caps{}, video_segment{}, audio_segment{};
};

// Test sources and fakesinks only. No arbitrary pipeline, URL, hardware or file input.
class GstSimulation final : public IMediaPort
{
  public:
    explicit GstSimulation(SimulationFault = SimulationFault::None);
    ~GstSimulation() override;
    GstSimulation(const GstSimulation&) = delete;
    GstSimulation& operator=(const GstSimulation&) = delete;
    bool start(const Operation&, const Spec&) override;
    void cancel(const Operation&) override;
    std::vector<Event> poll() override;
    MediaStats stats() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
