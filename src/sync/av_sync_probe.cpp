#include "gst_av_sync_measurement.hpp"
#include <gst/gst.h>
#include <gst/video/video.h>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>

namespace
{
constexpr unsigned sample_rate = 48000;
constexpr double pi = 3.14159265358979323846;

bool pulse(double seconds, double offset, double duration, double interval)
{
    for (int index = 0; index < 3; ++index)
    {
        const double start = 1.0 + index * interval;
        if (seconds >= start + offset && seconds < start + offset + duration)
        {
            return true;
        }
    }
    return false;
}

struct Context
{
    double offset_seconds{};
    double marker_interval_seconds{2};
    std::mutex mutex;
    bool callback_failed{false};
};

struct Pipeline
{
    GstElement* element{};

    explicit Pipeline(const std::string& graph)
    {
        GError* error = nullptr;
        element = gst_parse_launch(graph.c_str(), &error);
        if (error || !element)
        {
            const std::string detail = error ? error->message : "Pipeline missing";
            g_clear_error(&error);
            if (element)
            {
                gst_object_unref(element);
                element = nullptr;
            }
            throw std::runtime_error(detail);
        }
    }

    ~Pipeline()
    {
        gst_element_set_state(element, GST_STATE_NULL);
        gst_object_unref(element);
    }

    void run()
    {
        auto* bus = gst_element_get_bus(element);
        const auto state = gst_element_set_state(element, GST_STATE_PLAYING);
        auto* message = state == GST_STATE_CHANGE_FAILURE
                            ? nullptr
                            : gst_bus_timed_pop_filtered(
                                  bus,
                                  20 * GST_SECOND,
                                  static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        const bool success = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
        std::string detail = "Media pipeline failed or timed out";
        if (message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
        {
            GError* error = nullptr;
            gst_message_parse_error(message, &error, nullptr);
            detail = error ? error->message : detail;
            g_clear_error(&error);
        }
        if (message)
        {
            gst_message_unref(message);
        }
        gst_object_unref(bus);
        gst_element_set_state(element, GST_STATE_NULL);
        if (!success)
        {
            throw std::runtime_error(detail);
        }
    }
};

GstPadProbeReturn generate(GstPad* pad, GstPadProbeInfo* probe, gpointer data) noexcept
{
    auto& context = *static_cast<Context*>(data);
    auto* buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(probe));
    GST_PAD_PROBE_INFO_DATA(probe) = buffer;
    auto* caps = gst_pad_get_current_caps(pad);
    bool valid = buffer && caps && GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(buffer));
    if (valid && gst_structure_has_name(gst_caps_get_structure(caps, 0), "video/x-raw"))
    {
        GstVideoInfo info{};
        GstVideoFrame frame{};
        valid = gst_video_info_from_caps(&info, caps)
                && gst_video_frame_map(&frame, &info, buffer, GST_MAP_WRITE);
        if (valid)
        {
            const auto value = pulse(GST_BUFFER_PTS(buffer) / double(GST_SECOND),
                                     0,
                                     0.10,
                                     context.marker_interval_seconds)
                                   ? 235
                                   : 16;
            auto* luma = static_cast<unsigned char*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
            for (int row = 0; row < info.height; ++row)
            {
                std::memset(
                    luma + row * GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0), value, info.width);
            }
            gst_video_frame_unmap(&frame);
        }
    }
    else if (valid)
    {
        GstMapInfo map{};
        valid = gst_buffer_map(buffer, &map, GST_MAP_WRITE);
        if (valid)
        {
            const auto first =
                gst_util_uint64_scale_round(GST_BUFFER_PTS(buffer), sample_rate, GST_SECOND);
            for (std::size_t index = 0; index < map.size / 2; ++index)
            {
                const double seconds = static_cast<double>(first + index) / sample_rate;
                const auto value = static_cast<std::int16_t>(
                    pulse(seconds, context.offset_seconds, 0.08, context.marker_interval_seconds)
                        ? 0.65 * 32767 * std::sin(2 * pi * 1000 * seconds)
                        : 0);
                GST_WRITE_UINT16_LE(map.data + index * 2, static_cast<std::uint16_t>(value));
            }
            gst_buffer_unmap(buffer, &map);
        }
    }
    if (caps)
    {
        gst_caps_unref(caps);
    }
    if (!valid)
    {
        std::lock_guard<std::mutex> lock(context.mutex);
        context.callback_failed = true;
    }
    return valid ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
}

void print_array(const std::vector<double>& values)
{
    std::cout << '[';
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        if (index)
        {
            std::cout << ',';
        }
        std::cout << values[index];
    }
    std::cout << ']';
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(nullptr, nullptr);
    try
    {
        bool k7 = false;
        int offset = 0, expected = 0;
        int marker_interval_ms = 2000;
        std::string output;
        for (int index = 1; index < argc; ++index)
        {
            const std::string argument = argv[index];
            if (argument == "--k7")
            {
                k7 = true;
            }
            else if ((argument == "--offset-ms" || argument == "--expect-ms"
                      || argument == "--output" || argument == "--marker-interval-ms")
                     && index + 1 < argc)
            {
                const std::string value = argv[++index];
                if (argument == "--output")
                {
                    output = value;
                }
                else
                {
                    std::size_t consumed = 0;
                    const int number = std::stoi(value, &consumed);
                    if (consumed != value.size())
                    {
                        throw std::runtime_error("Expected an integer");
                    }
                    if (argument == "--marker-interval-ms")
                    {
                        if (number < 2000 || number > 60000)
                        {
                            throw std::runtime_error("Marker interval must be 2000..60000 ms");
                        }
                        marker_interval_ms = number;
                    }
                    else
                    {
                        if (number < -500 || number > 500)
                        {
                            throw std::runtime_error("Offset must be within +/-500 ms");
                        }
                        (argument == "--offset-ms" ? offset : expected) = number;
                    }
                }
            }
            else
            {
                throw std::runtime_error("Unknown or incomplete argument");
            }
        }
        if (output.empty())
        {
            throw std::runtime_error("--output FILE is required");
        }
        Context context;
        rkrobot::GstAvSyncMeasurement observation;
        context.offset_seconds = offset / 1000.0;
        context.marker_interval_seconds = marker_interval_ms / 1000.0;
        const int duration_ms = 2 * marker_interval_ms + 3000;
        const int video_buffers = (duration_ms * 30 + 999) / 1000;
        const int audio_buffers = (duration_ms + 9) / 10;
        {
            const auto encoder = k7 ? "mpph265enc bps=800000 gop=30 max-pending=4"
                                    : "x265enc tune=zerolatency bitrate=800 key-int-max=30";
            Pipeline writer(
                std::string("videotestsrc num-buffers=") + std::to_string(video_buffers)
                + " pattern=black ! " + "video/x-raw,format=" + (k7 ? "NV12" : "I420")
                + ",width=320,height=240,framerate=30/1 ! identity name=video_marks ! " + encoder
                + " ! h265parse config-interval=-1 ! "
                  "video/x-h265,stream-format=byte-stream,alignment=au ! queue ! mux. "
                + "audiotestsrc num-buffers=" + std::to_string(audio_buffers)
                + " samplesperbuffer=480 wave=silence ! "
                  "audio/x-raw,format=S16LE,rate=48000,channels=1 ! identity name=audio_marks ! "
                  "voaacenc ! aacparse ! queue ! mux. "
                  "mpegtsmux name=mux alignment=7 ! filesink name=output sync=false");
            auto* file = gst_bin_get_by_name(GST_BIN(writer.element), "output");
            g_object_set(file, "location", output.c_str(), nullptr);
            gst_object_unref(file);
            for (const auto* name : {"video_marks", "audio_marks"})
            {
                auto* element = gst_bin_get_by_name(GST_BIN(writer.element), name);
                auto* pad = gst_element_get_static_pad(element, "src");
                gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, generate, &context, nullptr);
                gst_object_unref(pad);
                gst_object_unref(element);
            }
            writer.run();
        }
        {
            Pipeline reader(
                std::string("filesrc name=input ! tsdemux name=demux ")
                + "demux. ! queue ! video/x-h265 ! h265parse ! "
                + (k7 ? "mppvideodec" : "avdec_h265")
                + " ! videoconvert ! video/x-raw,format=GRAY8 ! "
                  "fakesink name=video signal-handoffs=true sync=false "
                  "demux. ! queue ! audio/mpeg ! aacparse ! faad ! audioconvert ! audioresample ! "
                  "audio/x-raw,format=S16LE,rate=48000,channels=1 ! "
                  "fakesink name=audio signal-handoffs=true sync=false");
            auto* file = gst_bin_get_by_name(GST_BIN(reader.element), "input");
            g_object_set(file, "location", output.c_str(), nullptr);
            gst_object_unref(file);
            observation.attach(reader.element);
            reader.run();
        }
        if (context.callback_failed)
        {
            throw std::runtime_error("Content generation or measurement callback failed");
        }
        const auto result = observation.snapshot(expected, 40.0, marker_interval_ms).content;
        std::cout
            << "{\"scope\":\"decoded MPEG-TS flash/tone; excludes network and physical outputs\","
            << "\"backend\":\"" << (k7 ? "MPP" : "x265") << "\",\"injected_ms\":" << offset
            << ",\"expected_ms\":" << expected << ",\"video_markers_ms\":";
        print_array(result.video_markers_ms);
        std::cout << ",\"audio_markers_ms\":";
        print_array(result.audio_markers_ms);
        std::cout << ",\"audio_minus_video_ms\":";
        print_array(result.audio_minus_video_ms);
        std::cout << ",\"maximum_error_ms\":";
        if (result.maximum_error_ms)
        {
            std::cout << *result.maximum_error_ms;
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"invalid_timestamps\":" << result.invalid_timestamps
                  << ",\"timestamp_regressions\":" << result.timestamp_regressions
                  << ",\"tolerance_ms\":40,\"passed\":" << (result.passed ? "true" : "false")
                  << "}\n";
        return result.passed ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
