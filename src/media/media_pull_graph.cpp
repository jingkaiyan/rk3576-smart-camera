#include "audio_output.hpp"
#include "media_pull_graph.hpp"
#include "media_stream.hpp"
#include <stdexcept>

namespace rkrobot
{
namespace
{
std::string video_output(bool local_playback, bool shared_output)
{
    if (local_playback)
    {
        return "queue max-size-buffers=3 max-size-bytes=0 max-size-time=0 ! "
               "glupload ! glcolorconvert ! video/x-raw(memory:GLMemory),format=RGBA ! "
               "glimagesink name=video sync=true force-aspect-ratio=true "
               "enable-last-sample=false ";
    }
    return shared_output ? "fakesink name=video signal-handoffs=true sync=true async=false "
                           "enable-last-sample=false "
                         : "fakesink name=video sync=false async=false enable-last-sample=false ";
}

std::string audio_output(bool local_playback, bool shared_output)
{
    if (local_playback)
    {
        return audio_output_config().graph("audio", "rk3576-player");
    }
    return shared_output ? "fakesink name=audio signal-handoffs=true sync=false async=false "
                           "enable-last-sample=false "
                         : "fakesink name=audio sync=false async=false enable-last-sample=false ";
}

} // namespace

std::string build_pull_graph(const StreamOptions& options,
                             StreamProtocol protocol,
                             bool shared_output,
                             SrtTiming timing)
{
    if (protocol != StreamProtocol::Srt
        || (timing != SrtTiming::RecoverFromPcr && timing != SrtTiming::PreservePts))
    {
        throw std::invalid_argument("SRT timing policy is invalid for this protocol");
    }
    const auto input =
        timing == SrtTiming::PreservePts
            ? "srtsrc name=transport poll-timeout=100 ! tsdemux name=demux ignore-pcr=true "
            : "srtsrc name=transport poll-timeout=100 ! tsdemux name=demux ";
    std::string decoder;
    if (options.capture.input == RecordingInput::K7Imx415)
    {
        decoder =
            "mppvideodec format=NV12 ignore-error=false max-errors=1 ! video/x-raw,format=NV12";
        if (shared_output)
        {
            decoder += ",pixel-aspect-ratio=1/1";
        }
        decoder += " ! ";
    }
    else
    {
        decoder = shared_output ? "avdec_h265 ! video/x-raw,pixel-aspect-ratio=1/1 ! "
                                : "avdec_h265 ! ";
    }
    return std::string(input)
           + "demux. ! queue max-size-buffers=8 max-size-bytes=1048576 max-size-time=500000000 ! "
             "video/x-h265 ! h265parse ! video/x-h265,stream-format=byte-stream,alignment=au ! "
           + decoder + video_output(options.local_playback, shared_output)
           + "demux. ! queue max-size-buffers=16 max-size-bytes=1048576 max-size-time=500000000 ! "
             "audio/mpeg,mpegversion=4 ! aacparse ! faad ! "
           + (shared_output ? "audioconvert ! audioresample ! "
                              "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! "
                            : "")
           + audio_output(options.local_playback, shared_output);
}

} // namespace rkrobot
