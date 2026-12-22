#pragma once
#include <gst/gst.h>
#include <atomic>
#include <cstdint>

namespace rkrobot
{
enum class RtspAudioCodec
{
    Aac,
    Opus
};

struct RtspTrackRouting
{
    std::uint64_t video{}, audio{}, rejected{}, link_errors{};
};

// Routes already typed RTSP pads into independent queues, without delayed parse links.
// The owner must stop the pipeline before destroying the router.
class GstRtspTrackRouter
{
  public:
    ~GstRtspTrackRouter();
    GstRtspTrackRouter() = default;
    GstRtspTrackRouter(const GstRtspTrackRouter&) = delete;
    GstRtspTrackRouter& operator=(const GstRtspTrackRouter&) = delete;
    bool attach(GstElement* pipeline, RtspAudioCodec codec);
    RtspTrackRouting snapshot() const;

  private:
    static void pad_added(GstElement*, GstPad*, gpointer) noexcept;
    GstElement* source_{};
    GstPad* video_{};
    GstPad* audio_{};
    gulong handler_{};
    RtspAudioCodec codec_{RtspAudioCodec::Aac};
    std::atomic<std::uint64_t> video_count_{}, audio_count_{}, rejected_{}, errors_{};
};
} // namespace rkrobot
