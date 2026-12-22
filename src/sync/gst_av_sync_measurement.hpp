#pragma once
#include "av_sync_measurement.hpp"
#include <gst/gst.h>
#include <mutex>

namespace rkrobot
{
enum class GstAvTimestampBasis
{
    RunningTime,
    SenderNtpReference
};

struct GstAvSyncSnapshot
{
    AvSyncResult content;
    std::uint64_t video_frames{}, audio_buffers{};
    std::uint64_t audio_overlap_buffers{};
    double maximum_audio_overlap_ms{};
    std::uint64_t video_missing_reference{}, audio_missing_reference{};
};

// Observes GRAY8 video and mono 48 kHz S16LE fakesinks named video/audio.
// Stop the pipeline before destroying this observer.
class GstAvSyncMeasurement
{
  public:
    explicit GstAvSyncMeasurement(GstAvTimestampBasis basis = GstAvTimestampBasis::RunningTime)
        : basis_(basis)
    {
    }

    ~GstAvSyncMeasurement();
    void attach(GstElement* pipeline);
    GstAvSyncSnapshot
    snapshot(double expected_ms, double tolerance_ms, double marker_interval_ms = 2000) const;

  private:
    static void handoff(GstElement*, GstBuffer*, GstPad*, gpointer) noexcept;
    void observe(GstElement*, GstBuffer*, GstPad*);
    GstElement* video_{nullptr};
    GstElement* audio_{nullptr};
    gulong video_handler_{}, audio_handler_{};
    mutable std::mutex mutex_;
    AvSyncMeasurement content_;
    std::uint64_t video_frames_{}, audio_buffers_{};
    std::uint64_t audio_overlap_buffers_{};
    std::int64_t previous_audio_end_{-1}, maximum_audio_overlap_ns_{};
    bool failed_{false};
    GstAvTimestampBasis basis_;
    std::uint64_t video_missing_reference_{}, audio_missing_reference_{};
};
} // namespace rkrobot
