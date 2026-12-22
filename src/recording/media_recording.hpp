#pragma once
#include "speech_capture.hpp"
#include "media_control.hpp"

namespace rkrobot
{
struct RecordingSnapshot
{
    Operation operation;
    SpeechSnapshot speech;
    std::string phase{"Idle"};
    std::string artifact, detail;
    std::string clock;
    std::uint64_t video_buffers{}, audio_buffers{}, preview_buffers{}, preview_changes{};
    std::uint64_t encoded_video_buffers{}, encoded_audio_buffers{}, timestamp_errors{};
    bool preview_attached{false}, preview_pending{false}, commit_decided{false};
    std::string failure_reason{};
    std::string partial_cleanup{};
    unsigned segments_completed{}, retention_removed{};
    std::string segment_error;

    struct Segment
    {
        std::string artifact;
        std::uint64_t bytes{}, start_pts{}, end_pts{};
    };

    std::vector<Segment> segments; // Last 64 only; aggregate counters cover the session.
    std::uint64_t storage_limit_bytes{}, storage_budget_bytes{}, storage_reserve_bytes{},
        storage_used_before{}, storage_available_before{}, storage_checked_writes{},
        storage_allowed_end_bytes{};
    std::uint64_t audio_inserted_samples{}, audio_removed_samples{};
    std::uint64_t pcm_input_buffers{}, pcm_gap_events{}, pcm_missing_samples{},
        pcm_invalid_timestamps{};
};

class IRecordingControl : public IMediaPort
{
  public:
    virtual const char* backend_name() const = 0;

    // Graceful EOS/drain; acceptance is not artifact completion.
    virtual bool stop(const Operation&)
    {
        return false;
    }

    virtual bool preview(const Operation&, bool enabled) = 0;
    virtual RecordingSnapshot snapshot() const = 0;
};
} // namespace rkrobot
