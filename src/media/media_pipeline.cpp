#include "media_pipeline.hpp"
#include "shared_video_encoder.hpp"
#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace rkrobot
{
namespace
{
std::string video_encoder(const CaptureSettings& settings)
{
    const bool hardware = settings.input == RecordingInput::K7Imx415;
    const auto bitrate =
        settings.video_bitrate_bps ? settings.video_bitrate_bps : (hardware ? 2500000u : 256000u);
    if (hardware)
    {
        return "mpph265enc bps=" + std::to_string(bitrate)
               + " gop=" + std::to_string(settings.video_gop) + " max-pending=4 ! ";
    }
    return "x265enc tune=zerolatency speed-preset=veryfast bitrate="
           + std::to_string(bitrate / 1000) + " key-int-max=" + std::to_string(settings.video_gop)
           + " option-string=bframes=0 ! ";
}

std::string host_sources(const CaptureSettings& settings,
                         const Spec& spec,
                         bool inject_stream_error,
                         bool continuous)
{
    std::string video =
        "videotestsrc is-live=true "
        + (continuous ? std::string() : "num-buffers=" + std::to_string(spec.video_buffers))
        + " ! video/x-raw,format=I420,width=320,height=240,framerate=30/1 ! ";
    if (inject_stream_error)
    {
        video += "identity error-after=8 ! ";
    }
    video += "tee name=vraw allow-not-linked=true ! "
             "queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 ! ";
    video += video_encoder(settings);
    return video;
}

std::string host_audio(const Spec& spec, bool continuous)
{
    return "audiotestsrc is-live=true samplesperbuffer=960 "
           + (continuous ? std::string() : "num-buffers=" + std::to_string(spec.audio_buffers))
           + " ! audio/x-raw,format=S16LE,rate=48000,channels=1 ! ";
}

std::string device_video(const CaptureSettings& settings)
{
    return "v4l2src name=camera io-mode=mmap ! "
           "video/x-raw,format=NV12,width=1280,height=720 ! "
           "videorate skip-to-first=true ! video/x-raw,framerate=30/1 ! "
           "tee name=vraw allow-not-linked=true ! "
           "queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 ! "
           + video_encoder(settings);
}

std::string device_audio()
{
    return "alsasrc name=microphone ! audio/x-raw,format=S16LE,rate=48000,channels=2 ! "
           "queue max-size-buffers=8 max-size-bytes=0 max-size-time=0 ! "
           "audioconvert ! audio/x-raw,format=S16LE,rate=48000,channels=1 ! ";
}

std::string shared_video(const CaptureSettings& settings,
                         const Spec& spec,
                         bool continuous,
                         bool inject_stream_error)
{
    const bool camera = settings.input == RecordingInput::K7Imx415;
    std::string graph = "appsrc name=camera is-live=true format=time block=false ";
    if (!camera && !continuous)
    {
        graph += "num-buffers=" + std::to_string(spec.video_buffers) + " ";
    }
    graph += "! ";
    if (inject_stream_error)
    {
        graph += "identity error-after=8 ! ";
    }
    graph += "tee name=vraw allow-not-linked=true ! "
             "queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 ! ";
    graph += video_encoder(settings);
    return graph;
}
} // namespace

const char* recording_backend_name(RecordingInput input)
{
    if (input == RecordingInput::K7Imx415)
    {
        return "k7_imx415_mpp_h265_aac_recorder";
    }
    return "host_synthetic_h265_aac_recorder";
}

const char* recording_backend_name(const CaptureSettings& settings)
{
    if (settings.shared_encoder && settings.shared_encoder->hevc())
    {
        return settings.network_audio ? "shared_network_h265_aac_recorder"
                                      : "k7_imx415_mpp_h265_aac_recorder";
    }
    if (settings.network_audio)
    {
        return "shared_network_h265_aac_recorder";
    }
    if (!settings.speech_denoise)
    {
        return recording_backend_name(settings.input);
    }
    return settings.input == RecordingInput::K7Imx415 ? "k7_imx415_mpp_h265_aac_speex_recorder"
                                                      : "host_synthetic_h265_aac_speex_recorder";
}

void validate_capture_settings(const CaptureSettings& settings)
{
    if ((settings.video_bitrate_bps != 0
         && (settings.video_bitrate_bps < 100000 || settings.video_bitrate_bps > 20000000))
        || settings.video_gop < 1 || settings.video_gop > 300)
    {
        throw std::invalid_argument("video bitrate or GOP outside supported range");
    }
    if (settings.input != RecordingInput::K7Imx415
        && settings.input != RecordingInput::HostSynthetic)
    {
        throw std::invalid_argument("unknown recording input");
    }
    if (settings.network_audio
        && (!settings.shared_video || settings.shared_audio || settings.speech_denoise
            || settings.speech_vad))
    {
        throw std::invalid_argument(
            "network PCM requires its shared video owner without MIC processing");
    }
    if (settings.shared_audio
        && (settings.speech_denoise || settings.speech_vad))
    {
        throw std::invalid_argument("shared source already owns speech processing");
    }
    const std::string prefix = "/dev/video";
    const auto& device = settings.camera_device;
    if (device.compare(0, prefix.size(), prefix) != 0 || device.size() <= prefix.size()
        || device.size() > prefix.size() + 3
        || !std::all_of(device.begin() + prefix.size(),
                        device.end(),
                        [](unsigned char c)
                        {
                            return std::isdigit(c);
                        }))
    {
        throw std::invalid_argument("camera device must be /dev/videoN");
    }
}

bool accepts_recording_spec(RecordingInput input, const Spec& spec)
{
    if (input == RecordingInput::HostSynthetic)
    {
        return spec.duration_ms == 0;
    }
    const Spec defaults;
    return input == RecordingInput::K7Imx415 && spec.duration_ms >= 500 && spec.duration_ms <= 20000
           && spec.video_buffers == defaults.video_buffers
           && spec.audio_buffers == defaults.audio_buffers;
}

std::vector<const char*> recording_factories(RecordingInput input)
{
    std::vector<const char*> factories{"h265parse",
                                       "aacparse",
                                       "voaacenc",
                                       "audiorate",
                                       "mp4mux",
                                       "fdsink",
                                       "tee",
                                       "queue",
                                       "identity",
                                       "fakesink"};
    if (input == RecordingInput::K7Imx415)
    {
        factories.insert(factories.end(),
                         {"v4l2src", "videorate", "alsasrc", "audioconvert", "mpph265enc"});
    }
    else
    {
        factories.insert(factories.end(), {"videotestsrc", "audiotestsrc", "x265enc"});
    }
    return factories;
}

std::string recording_graph(const CaptureSettings& settings,
                            const Spec& spec,
                            int output_fd,
                            bool inject_stream_error,
                            bool continuous)
{
    validate_capture_settings(settings);
    if (output_fd < 0 || (!continuous && !accepts_recording_spec(settings.input, spec)))
    {
        throw std::invalid_argument("invalid recording graph parameters");
    }
    const bool device = settings.input == RecordingInput::K7Imx415;
    if (device && inject_stream_error)
    {
        throw std::invalid_argument("fault injection is host-only");
    }
    auto sources = encoded_capture_graph(settings, spec, continuous, inject_stream_error);
    if (settings.network_audio || settings.shared_audio)
    {
        // Cover missing PCM on the consumer running-time axis with silence.
        // Keep real samples at their original timestamps; never shift each track to zero.
        const auto raw_audio = sources.audio.find("capsfilter name=araw");
        if (raw_audio == std::string::npos)
        {
            throw std::logic_error("recording raw audio boundary missing");
        }
        sources.audio.insert(raw_audio,
                             "audiorate name=record_audio_coverage skip-to-first=false "
                             "tolerance=1000000 ! ");
    }
    return recording_mux_graph(sources, true, continuous, output_fd);
}

std::string recording_mux_graph(const EncodedCapture& sources, bool hevc, bool continuous, int output_fd)
{
    // Segment rotation synchronously commits the last file on storage.
    // Keep the extra allowance on compressed tracks, outside the shared encoder.
    const auto queue_time = continuous ? "5000000000" : "1000000000";
    const auto video_bytes = continuous ? "16777216" : "4194304";
    const auto audio_bytes = continuous ? "262144" : "65536";
    if (!hevc) throw std::invalid_argument("HEVC required");
    return sources.video + "video/x-h265,stream-format=hvc1,alignment=au ! " +
           "queue name=record_video_interleave max-size-buffers=0 max-size-bytes="
           + video_bytes + " max-size-time=" + queue_time + " ! mux.video_0 "
           + sources.audio
           + "queue name=record_audio_interleave max-size-buffers=0 max-size-bytes="
           + audio_bytes + " max-size-time=" + queue_time + " ! mux.audio_0 "
           "mp4mux name=mux ! fdsink name=record_file sync=false fd="
           + std::to_string(output_fd) + sources.auxiliary;
}

EncodedCapture encoded_capture_graph(const CaptureSettings& settings,
                                     const Spec& spec,
                                     bool continuous,
                                     bool inject_stream_error)
{
    validate_capture_settings(settings);
    if ((!continuous && !accepts_recording_spec(settings.input, spec))
        || (inject_stream_error && settings.input == RecordingInput::K7Imx415))
    {
        throw std::invalid_argument("invalid encoded capture parameters");
    }
    if (settings.shared_encoder)
    {
        if (!settings.shared_video || inject_stream_error)
        {
            throw std::invalid_argument("Shared encoder requires a raw source and no injection");
        }
    }
    const bool device = settings.input == RecordingInput::K7Imx415;
    const auto video =
        settings.shared_encoder ? std::string("appsrc name=encoded_camera is-live=true format=time "
                                              "block=false ! identity name=vraw ! ")
        : settings.shared_video
            ? shared_video(settings, spec, continuous, inject_stream_error)
            : (device ? device_video(settings)
                      : host_sources(settings, spec, inject_stream_error, continuous));
    auto audio =
        (settings.shared_audio || settings.network_audio)
            ? std::string(
                  "appsrc name=microphone is-live=true format=time block=false max-buffers=8 "
                  "max-bytes=96000 max-time=200000000 leaky-type=downstream "
                  "caps=audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! ")
            : (device ? device_audio() : host_audio(spec, continuous));
    if (settings.speech_denoise)
    {
        audio += "rkspeechdenoise name=denoise ! ";
    }
    std::string auxiliary;
    if (settings.speech_vad)
    {
        audio += "tee name=speech_tee ! ";
        auxiliary = " speech_tee. ! queue max-size-buffers=8 max-size-bytes=96000 "
                    "max-size-time=200000000 leaky=downstream ! "
                    "fakesink name=speech_sink sync=false async=false "
                    "signal-handoffs=true enable-last-sample=false";
    }
    return {video + "h265parse name=vparse ! ",
            audio
                + "capsfilter name=araw ! "
                  "queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 ! "
                  "voaacenc bitrate=64000 ! aacparse name=aparse ! "
                  "audio/mpeg,mpegversion=4,stream-format=raw ! ",
            auxiliary};
}

} // namespace rkrobot
