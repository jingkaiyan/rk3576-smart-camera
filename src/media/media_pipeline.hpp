#pragma once
#include <memory>
#include "media_control.hpp"
#include <string>
#include <vector>

namespace rkrobot
{
class SharedAudioSource;
class SharedVideoSource;
class SharedVideoEncoder;
enum class RecordingInput
{
    HostSynthetic,
    K7Imx415
};

// 配置只在服务启动时设置；网络请求不能注入管线或修改设备路径。
struct CaptureSettings
{
    RecordingInput input{RecordingInput::HostSynthetic};
    std::string camera_device{"/dev/video51"};
    bool speech_denoise{false};
    bool speech_vad{false};
    std::shared_ptr<SharedAudioSource> shared_audio;
    std::shared_ptr<SharedVideoSource> shared_video;
    unsigned video_bitrate_bps{0}; // Zero keeps the existing backend default.
    unsigned video_gop{30};
    bool network_audio{false}; // PCM comes from the same shared network owner.
    std::shared_ptr<SharedVideoEncoder> shared_encoder; // Optional shared hardware encoder.
};

struct EncodedCapture
{
    std::string video;
    std::string audio;
    std::string auxiliary;
};

EncodedCapture encoded_capture_graph(const CaptureSettings&,
                                     const Spec&,
                                     bool continuous,
                                     bool inject_stream_error = false);

const char* recording_backend_name(RecordingInput input);
const char* recording_backend_name(const CaptureSettings& settings);
void validate_capture_settings(const CaptureSettings& settings);
bool accepts_recording_spec(RecordingInput input, const Spec& spec);
std::vector<const char*> recording_factories(RecordingInput input);
std::string recording_mux_graph(const EncodedCapture&, bool hevc, bool continuous, int output_fd);
std::string recording_graph(const CaptureSettings& settings,
                            const Spec& spec,
                            int output_fd,
                            bool inject_stream_error,
                            bool continuous = false);
} // namespace rkrobot
