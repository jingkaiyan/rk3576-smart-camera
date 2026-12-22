#pragma once
#include "media_recording.hpp"
#include "media_pipeline.hpp"
#include "recording_storage.hpp"
#include "recording_segments.hpp"
#include <memory>

namespace rkrobot
{
enum class RecordingFault
{
    None,
    StreamError,
    IgnoreEos,
    BeforeCommit
};

struct RecorderOptions
{
    unsigned preview_delay_us{0}; // Diagnostic slow branch, not IPC input.
    unsigned finalization_timeout_ms{2000};
    RecordingFault fault{RecordingFault::None};
    unsigned segment_ms{0}; // Zero preserves the existing single-file path.
    RecordingSegments::Maintenance segment_maintenance;
    CaptureSettings capture;
    RecordingStoragePolicy storage;
    bool retain_failed_partials{
        true}; // Diagnostics keep evidence; interactive callers can discard.
};

// 显式选择主机或 K7 输入，复用相同的取消、EOS 与制品提交生命周期。
class GstRecorder final : public IRecordingControl
{
  public:
    explicit GstRecorder(const std::string& private_artifact_directory, RecorderOptions = {});
    ~GstRecorder() override;
    GstRecorder(const GstRecorder&) = delete;
    GstRecorder& operator=(const GstRecorder&) = delete;
    bool supports_spec(const Spec&) const override;
    const char* backend_name() const override;
    bool start(const Operation&, const Spec&) override;
    void cancel(const Operation&) override;
    bool stop(const Operation&) override;
    bool preview(const Operation&, bool) override;
    std::vector<Event> poll() override;
    RecordingSnapshot snapshot() const override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
