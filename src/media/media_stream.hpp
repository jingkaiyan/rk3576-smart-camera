#pragma once
#include "speech_capture.hpp"
#include "media_control.hpp"
#include "media_pipeline.hpp"
#include "media_diagnostics.hpp"
#include <memory>

namespace rkrobot
{
enum class StreamDirection
{
    Publish,
    Pull
};
enum class StreamProtocol
{
    Srt = 1
};

struct StreamOptions
{
    StreamDirection direction{StreamDirection::Publish};
    CaptureSettings capture;
    std::string endpoint;
    bool direct_output{false};
    bool local_playback{false};
    bool continuous{false};    // Explicit opt-in; duration_ms must be zero.
    bool graceful_stop{false}; // User stop drains; destruction/legacy cancellation still abort.
};

struct StreamSnapshot
{
    Operation operation;
    SpeechSnapshot speech;
    std::string phase{"Idle"};
    std::string detail;
    std::string video_caps;
    std::string audio_caps;
    std::uint64_t video_buffers{0};
    std::uint64_t audio_buffers{0};
    std::uint64_t transport_buffers{0};
    std::uint64_t timestamp_errors{0};
    std::uint64_t warnings{0};
    bool direct_output{false};
    bool local_playback{false};
    bool stop_drained{false}, tail_settled{false};
    std::string stop_detail;
    std::string clock;
    MediaDiagnostic last_error;
    MediaDiagnostic last_warning;
    StreamNetworkSnapshot network;
};

StreamProtocol validate_stream_options(const StreamOptions& options);
std::string stream_backend_name(const StreamOptions& options);

class IStreamControl : public IMediaPort
{
  public:
    virtual std::string backend_name() const = 0;
    virtual StreamSnapshot snapshot() const = 0;
};

// 网络端点只在启动时配置；一次任务仅负责一个方向，不隐式抢占另一条采集管线。
class GstStream final : public IStreamControl
{
  public:
    explicit GstStream(StreamOptions options);
    ~GstStream() override;
    GstStream(const GstStream&) = delete;
    GstStream& operator=(const GstStream&) = delete;
    bool supports_spec(const Spec&) const override;
    bool start(const Operation&, const Spec&) override;
    void cancel(const Operation&) override;
    std::vector<Event> poll() override;
    std::string backend_name() const override;
    StreamSnapshot snapshot() const override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
