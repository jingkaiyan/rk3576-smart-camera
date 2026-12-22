#pragma once
#include "media_timeline.hpp"
#include "media_pull_graph.hpp"
#include <cstdint>
#include <memory>
#include <string>

typedef struct _GstElement GstElement;

namespace rkrobot
{
struct StreamOptions;

struct CameraProfile
{
    unsigned width, height, fps, recording_bitrate_bps;
};

CameraProfile camera_profile(const std::string& name);
// The caller closes the returned advisory-lock descriptor.
// Returns an ownership-file FD, not a video ioctl FD. Caller closes it after capture stops.
int acquire_k7_camera_lease(const std::string& device);

enum class SharedDeliveryPolicy
{
    LatestFrame,
    SinglePendingVideo,
    Ordered
};

struct SharedVideoSnapshot
{
    std::uint64_t frames{};
    std::uint64_t rejected_frames{};
    std::uint64_t delivery_errors{};
    unsigned subscribers{};
    unsigned audio_subscribers{};
    std::uint64_t audio_frames{};
    // Source-wide subscriber delivery attempts; not device samples or exact losses.
    std::uint64_t audio_target_not_ready{};
    std::uint64_t audio_invalid_time{};
    std::uint64_t audio_before_target_base{};
    std::uint64_t audio_submitted{};
    std::uint64_t audio_first_submitted_pts_ns{UINT64_MAX};
    std::uint64_t ordered_queue_overflows{}, ordered_video_peak{}, ordered_audio_peak{};
    int width{};
    int height{};
    std::string raw_caps;
    std::string decoder;
    MediaTimelineSnapshot timeline;
    bool timestamp_guard_enabled{false};
    std::string timestamp_fault;
    std::uint64_t timestamp_rejected{};
    std::uint64_t native_frames{}, rate_output_frames{}, rate_dropped_frames{};
    std::uint64_t capture_pool_size{}, capture_leased_peak{}, capture_wait_max_us{};
    std::uint64_t delivery_latency_ns{};
    std::uint64_t capture_sequence_gaps{}, capture_frames{}, capture_wait_us{};
};

// One persistent raw-video owner for camera, test or network input.
// Stopping a subscriber must not stop this input.
// attach/check are control-owner methods; delivery callbacks never call Qt.
class SharedVideoSource
{
  public:
    explicit SharedVideoSource(bool camera, const std::string& profile = "1080p");
    explicit SharedVideoSource(const StreamOptions& pull,
                               SrtTiming timing = SrtTiming::RecoverFromPcr);
    ~SharedVideoSource();
    SharedVideoSource(const SharedVideoSource&) = delete;
    SharedVideoSource& operator=(const SharedVideoSource&) = delete;
    void attach(GstElement* pipeline,
                SharedDeliveryPolicy policy = SharedDeliveryPolicy::LatestFrame);
    // Network PCM, appsrc named microphone.
    void attach_audio(GstElement* pipeline,
                      SharedDeliveryPolicy policy = SharedDeliveryPolicy::LatestFrame);
    bool network() const;
    void check();
    // Network fault barrier: stop delivery/input before consumers are torn down.
    void quiesce_network();
    bool retryable_network_failure() const;
    bool close(); // Capture owner only; consumers must already be stopped.
    SharedVideoSnapshot snapshot() const;
    bool camera() const;
    int configured_width() const;
    unsigned encoder_bitrate_limit() const;
    bool nv12() const;
    unsigned recording_bitrate() const;

  private:
    void attach_stream(GstElement* pipeline, bool audio, SharedDeliveryPolicy policy);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
