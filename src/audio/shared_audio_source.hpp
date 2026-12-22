#pragma once
#include "speech_capture.hpp"
typedef struct _GstElement GstElement;
#include <memory>

namespace rkrobot
{
struct SharedAudioDeliverySnapshot
{
    std::uint64_t submitted_buffers{}, target_not_ready{}, before_target_base{}, invalid_time{};
    std::uint64_t queue_overflows{}, flow_errors{}, peak_queue_buffers{}, peak_queue_bytes{};
};

// Owns one persistent input. Media pipelines subscribe, but cannot stop this source.
class SharedAudioSource
{
  public:
    SharedAudioSource(bool microphone, bool denoise);
    ~SharedAudioSource();
    void attach(GstElement* media_pipeline);
    SharedAudioDeliverySnapshot delivery() const;
    SpeechSnapshot speech() const;
    void check();
    bool microphone() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
