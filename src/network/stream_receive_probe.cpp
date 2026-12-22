#include "gst_rtsp_track_router.hpp"
#include "media_timeline.hpp"
#include <gst/gst.h>
#include <chrono>
#include <atomic>
#include <csignal>
#include <cmath>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

struct Options
{
    std::string uri;
    bool opus{};
    unsigned seconds{30};
    unsigned expected_fps{60};
};

unsigned number(const std::string& text, unsigned low, unsigned high)
{
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos)
    {
        throw std::invalid_argument("Expected an unsigned decimal number");
    }
    const auto value = std::stoul(text);
    if (value < low || value > high)
    {
        throw std::invalid_argument("Option outside allowed range");
    }
    return static_cast<unsigned>(value);
}

Options parse(int argc, char** argv)
{
    Options options;
    for (int i = 1; i < argc; ++i)
    {
        const std::string key = argv[i];
        if (++i == argc)
        {
            throw std::invalid_argument("Missing option value");
        }
        const std::string value = argv[i];
        if (key == "--uri")
        {
            options.uri = value;
        }
        else if (key == "--seconds")
        {
            options.seconds = number(value, 15, 180);
        }
        else if (key == "--expected-fps")
        {
            options.expected_fps = number(value, 1, 120);
        }
        else if (key == "--audio" && (value == "aac" || value == "opus"))
        {
            options.opus = value == "opus";
        }
        else
        {
            throw std::invalid_argument("Unknown or invalid option");
        }
    }
    if (options.uri.rfind("rtsp://", 0) != 0 || options.uri.size() > 1024
        || options.uri.find_first_of("@\r\n\t ") != std::string::npos
        || !gst_uri_is_valid(options.uri.c_str()))
    {
        throw std::invalid_argument("A valid RTSP URI without userinfo is required");
    }
    return options;
}

struct Observer
{
    struct Track
    {
        Observer* owner;
        bool audio;
        GstSegment segment;
        gint64 last_us{};
        bool reset{true};

        Track(Observer* value, bool is_audio)
            : owner(value),
              audio(is_audio)
        {
            gst_segment_init(&segment, GST_FORMAT_TIME);
        }
    } video{this, false}, audio{this, true};

    std::mutex mutex;
    rkrobot::MediaTimeline timeline;
    bool measuring{};
    unsigned width{}, height{};

    static GstPadProbeReturn observe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        auto& track = *static_cast<Track*>(data);
        auto& self = *track.owner;
        std::lock_guard<std::mutex> lock(self.mutex);
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)
        {
            auto* event = GST_PAD_PROBE_INFO_EVENT(info);
            if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT)
            {
                const GstSegment* segment = nullptr;
                gst_event_parse_segment(event, &segment);
                if (segment && segment->format == GST_FORMAT_TIME)
                {
                    track.segment = *segment;
                }
                track.reset = true;
            }
            if (!track.audio && GST_EVENT_TYPE(event) == GST_EVENT_CAPS)
            {
                GstCaps* caps = nullptr;
                gst_event_parse_caps(event, &caps);
                const auto* structure = gst_caps_get_structure(caps, 0);
                int width{}, height{};
                if (gst_structure_get_int(structure, "width", &width) && width > 0)
                {
                    self.width = static_cast<unsigned>(width);
                }
                if (gst_structure_get_int(structure, "height", &height) && height > 0)
                {
                    self.height = static_cast<unsigned>(height);
                }
            }
        }
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        {
            auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
            track.last_us = g_get_monotonic_time();
            if (!self.measuring)
            {
                return GST_PAD_PROBE_OK;
            }
            const auto pts = GST_BUFFER_PTS(buffer);
            const auto running =
                GST_CLOCK_TIME_IS_VALID(pts)
                    ? gst_segment_to_running_time(&track.segment, GST_FORMAT_TIME, pts)
                    : GST_CLOCK_TIME_NONE;
            std::optional<std::int64_t> time;
            if (GST_CLOCK_TIME_IS_VALID(running)
                && running <= static_cast<guint64>(std::numeric_limits<std::int64_t>::max()))
            {
                time = static_cast<std::int64_t>(running);
            }
            if (!time)
            {
                static std::atomic<unsigned> warnings{0};
                if (++warnings <= 6)
                {
                    g_printerr("invalid receive PTS: audio=%d pts=%" G_GUINT64_FORMAT
                               " running=%" G_GUINT64_FORMAT
                               " flags=%u bytes=%zu segment-start=%" G_GUINT64_FORMAT "\n",
                               track.audio,
                               pts,
                               running,
                               GST_BUFFER_FLAGS(buffer),
                               gst_buffer_get_size(buffer),
                               track.segment.start);
                }
            }
            const bool discontinuity =
                track.reset || GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT);
            self.timeline.observe(track.audio, time, track.last_us * 1000, discontinuity);
            track.reset = false;
        }
        return GST_PAD_PROBE_OK;
    }

    void attach(GstElement* pipeline, const char* name, Track& track)
    {
        auto* element = gst_bin_get_by_name(GST_BIN(pipeline), name);
        auto* pad = element ? gst_element_get_static_pad(element, "sink") : nullptr;
        if (element)
        {
            gst_object_unref(element);
        }
        if (!pad)
        {
            throw std::runtime_error("Missing receive observer sink");
        }
        const auto id =
            gst_pad_add_probe(pad,
                              static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER
                                                           | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM),
                              observe,
                              &track,
                              nullptr);
        gst_object_unref(pad);
        if (!id)
        {
            throw std::runtime_error("Cannot observe receive track");
        }
    }
};

class Pipeline
{
  public:
    explicit Pipeline(const Options& options, Observer& observer)
    {
        const std::string graph =
            "rtspsrc name=input protocols=tcp latency=100 drop-on-latency=false "
            "queue name=video_input max-size-buffers=8 max-size-bytes=0 max-size-time=200000000 ! "
            "application/x-rtp,media=video,encoding-name=H265 ! rtph265depay ! h265parse ! "
            "video/x-h265,alignment=au ! fakesink name=video sync=false async=false "
            "enable-last-sample=false "
            "queue name=audio_input max-size-buffers=16 max-size-bytes=0 max-size-time=200000000 ! "
            "application/x-rtp,media=audio,encoding-name="
            + std::string(options.opus ? "OPUS ! rtpopusdepay"
                                       : "MPEG4-GENERIC ! rtpmp4gdepay ! aacparse")
            + " ! fakesink name=audio sync=false async=false enable-last-sample=false";
        GError* error = nullptr;
        value_ = gst_parse_launch(graph.c_str(), &error);
        if (error || !value_)
        {
            if (error)
            {
                g_error_free(error);
            }
            if (value_)
            {
                gst_object_unref(value_);
            }
            value_ = nullptr;
            throw std::runtime_error("Cannot construct receive graph");
        }
        try
        {
            auto* source = gst_bin_get_by_name(GST_BIN(value_), "input");
            g_object_set(source, "location", options.uri.c_str(), nullptr);
            gst_object_unref(source);
            if (!router_.attach(value_,
                                options.opus ? rkrobot::RtspAudioCodec::Opus
                                             : rkrobot::RtspAudioCodec::Aac))
            {
                throw std::runtime_error("Cannot route receive tracks");
            }
            observer.attach(value_, "video", observer.video);
            observer.attach(value_, "audio", observer.audio);
            bus_ = gst_element_get_bus(value_);
            if (gst_element_set_state(value_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
            {
                throw std::runtime_error("Receive pipeline cannot start");
            }
        }
        catch (...)
        {
            stop();
            throw;
        }
    }

    ~Pipeline()
    {
        stop();
    }

    void stop()
    {
        if (value_)
        {
            gst_element_set_state(value_, GST_STATE_NULL);
            gst_object_unref(value_);
            value_ = nullptr;
        }
        if (bus_)
        {
            gst_object_unref(bus_);
            bus_ = nullptr;
        }
    }

    bool poll()
    {
        auto* message = gst_bus_timed_pop_filtered(
            bus_,
            20 * GST_MSECOND,
            static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        if (!message)
        {
            return router_.snapshot().link_errors == 0;
        }
        gst_message_unref(message);
        return false;
    }

  private:
    GstElement* value_{};
    GstBus* bus_{};
    rkrobot::GstRtspTrackRouter router_;
};

void optional(std::optional<double> value)
{
    if (value && std::isfinite(*value))
    {
        std::cout << *value;
    }
    else
    {
        std::cout << "null";
    }
}

int run(const Options& options)
{
    Observer observer;
    Pipeline pipeline(options, observer);
    const auto start = g_get_monotonic_time();
    gint64 measure_start{};
    std::string failure;
    while (g_get_monotonic_time() - start < options.seconds * G_USEC_PER_SEC)
    {
        if (interrupted)
        {
            failure = "interrupted";
            break;
        }
        if (!pipeline.poll())
        {
            failure = "transport_or_routing_failure";
            break;
        }
        const auto now = g_get_monotonic_time();
        std::lock_guard<std::mutex> lock(observer.mutex);
        if (!measure_start && now - start >= 3 * G_USEC_PER_SEC)
        {
            observer.measuring = true;
            measure_start = now;
        }
        if (now - start > 6 * G_USEC_PER_SEC)
        {
            if (now - observer.video.last_us > 2 * G_USEC_PER_SEC)
            {
                failure = "video_stalled_or_missing";
                break;
            }
            if (now - observer.audio.last_us > 2 * G_USEC_PER_SEC)
            {
                failure = "audio_stalled_or_missing";
                break;
            }
        }
    }
    const auto end = g_get_monotonic_time();
    pipeline.stop(); // No callbacks may outlive the observer.
    const auto state = observer.timeline.snapshot();
    const double seconds = measure_start ? (end - measure_start) / 1e6 : 0;
    const double fps = seconds > 0 ? state.video.samples / seconds : 0;
    const bool valid_pts = state.video.invalid_pts == 0 && state.audio.invalid_pts == 0
                           && state.video.regressions == 0 && state.audio.regressions == 0;
    if (failure.empty())
    {
        if (seconds < 10)
        {
            failure = "insufficient_measurement_window";
        }
        else if (!valid_pts)
        {
            failure = "invalid_or_regressing_timestamps";
        }
        else if (fps < options.expected_fps * .9)
        {
            failure = "receive_rate_below_budget";
        }
        else if (state.audio.samples < 100)
        {
            failure = "insufficient_audio_packets";
        }
        else if (!observer.width || !observer.height)
        {
            failure = "video_caps_missing";
        }
    }
    const bool passed = failure.empty();
    std::cout << "{\"passed\":" << (passed ? "true" : "false")
              << ",\"scope\":\"Parsed received H265/audio timing; no pixel mapping or physical "
                 "lip-sync claim\""
              << ",\"failure\":\"" << failure << "\",\"measurement_seconds\":" << seconds
              << ",\"video_frames\":" << state.video.samples
              << ",\"audio_packets\":" << state.audio.samples << ",\"received_fps\":" << fps
              << ",\"width\":" << observer.width << ",\"height\":" << observer.height
              << ",\"invalid_pts\":" << state.video.invalid_pts + state.audio.invalid_pts
              << ",\"regressions\":" << state.video.regressions + state.audio.regressions
              << ",\"video_rate_error_ppm\":";
    optional(state.video.rate_error_ppm);
    std::cout << ",\"audio_rate_error_ppm\":";
    optional(state.audio.rate_error_ppm);
    std::cout << ",\"video_minus_audio_arrival_corrected_pts_ms\":";
    optional(state.relative_offset_ms);
    std::cout << "}\n";
    return passed ? 0 : 1;
}
} // namespace

int main(int argc, char** argv)
{
    if (std::signal(SIGINT, interrupt) == SIG_ERR || std::signal(SIGTERM, interrupt) == SIG_ERR)
    {
        return 2;
    }
    gst_init(&argc, &argv);
    try
    {
        return run(parse(argc, argv));
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
