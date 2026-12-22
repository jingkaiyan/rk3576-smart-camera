#include "gst_av_sync_measurement.hpp"
#include "gst_rtsp_track_router.hpp"
#include <gst/gst.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <iomanip>
#include <stdexcept>
#include <string>
#include <thread>

namespace
{
struct Options
{
    std::string uri;
    bool opus{}, k7{}, ntp_sync{}, rtp_info{}, reference_clock{};
    int expected{};
    int seconds{18};
};

Options parse(int argc, char** argv)
{
    Options options;
    for (int index = 1; index < argc; ++index)
    {
        const std::string argument = argv[index];
        if (argument == "--reference-clock")
        {
            options.reference_clock = true;
            continue;
        }
        if (argument == "--k7")
        {
            options.k7 = true;
            continue;
        }
        if (argument == "--ntp-sync")
        {
            options.ntp_sync = true;
            continue;
        }
        if (argument == "--rtp-info")
        {
            options.rtp_info = true;
            continue;
        }
        if (index + 1 >= argc)
        {
            throw std::invalid_argument("Incomplete option");
        }
        const std::string value = argv[++index];
        if (argument == "--uri")
        {
            options.uri = value;
        }
        else if (argument == "--audio" && (value == "aac" || value == "opus"))
        {
            options.opus = value == "opus";
        }
        else if (argument == "--expect-ms")
        {
            std::size_t consumed{};
            options.expected = std::stoi(value, &consumed);
            if (consumed != value.size() || options.expected < -500 || options.expected > 500)
            {
                throw std::invalid_argument("Expected offset must be within +/-500 ms");
            }
        }
        else if (argument == "--seconds")
        {
            std::size_t consumed{};
            options.seconds = std::stoi(value, &consumed);
            if (consumed != value.size() || options.seconds < 1 || options.seconds > 60)
            {
                throw std::invalid_argument("Duration must be 1..60 seconds");
            }
        }
        else
        {
            throw std::invalid_argument("Unknown or invalid option");
        }
    }
    if (options.uri.compare(0, 7, "rtsp://") != 0 || options.uri.size() > 1024
        || options.uri.find('@') != std::string::npos || !gst_uri_is_valid(options.uri.c_str()))
    {
        throw std::invalid_argument("A valid RTSP URI without userinfo is required");
    }
    if (options.ntp_sync && options.rtp_info)
    {
        throw std::invalid_argument("Choose one timing experiment");
    }
    return options;
}

class Pipeline
{
  public:
    explicit Pipeline(const Options& options)
    {
        const std::string graph =
            "rtspsrc name=input protocols=tcp latency=100 drop-on-latency=false "
            "queue name=video_input max-size-buffers=8 max-size-bytes=0 max-size-time=200000000 ! "
            "application/x-rtp,media=video,encoding-name=H265 ! "
            "rtph265depay ! h265parse ! "
            + std::string(options.k7 ? "mppvideodec" : "avdec_h265")
            + " ! videoconvert ! video/x-raw,format=GRAY8 ! "
              "fakesink name=video signal-handoffs=true sync=false async=false "
              "queue name=audio_input max-size-buffers=16 max-size-bytes=0 max-size-time=200000000 "
              "! "
              "application/x-rtp,media=audio,encoding-name="
            + (options.opus ? "OPUS ! identity name=audio_rtp ! rtpopusdepay ! "
                              "identity name=audio_encoded ! opusdec"
                            : "MPEG4-GENERIC ! identity name=audio_rtp ! rtpmp4gdepay ! "
                              "aacparse ! identity name=audio_encoded ! faad")
            + " ! audioconvert ! audioresample ! audio/x-raw,format=S16LE,rate=48000,channels=1 ! "
              "fakesink name=audio signal-handoffs=true sync=false async=false";
        GError* error = nullptr;
        value_ = gst_parse_launch(graph.c_str(), &error);
        if (error || !value_)
        {
            const std::string message = error ? error->message : "Pipeline missing";
            g_clear_error(&error);
            if (value_)
            {
                gst_object_unref(value_);
            }
            throw std::runtime_error(message);
        }
        auto* input = gst_bin_get_by_name(GST_BIN(value_), "input");
        if (!router_.attach(value_,
                            options.opus ? rkrobot::RtspAudioCodec::Opus
                                         : rkrobot::RtspAudioCodec::Aac))
        {
            gst_object_unref(input);
            gst_object_unref(value_);
            value_ = nullptr;
            throw std::runtime_error("Cannot attach RTSP track router");
        }
        g_object_set(input, "location", options.uri.c_str(), "ntp-sync", options.ntp_sync, nullptr);
        g_object_set(input, "add-reference-timestamp-meta", TRUE, nullptr);
        g_signal_connect(input, "new-manager", G_CALLBACK(observe_manager), this);
        g_signal_connect(input, "pad-added", G_CALLBACK(observe_source_pad), this);
        if (options.rtp_info)
        {
            g_object_set(input, "buffer-mode", 0, nullptr);
            g_signal_connect(input, "new-manager", G_CALLBACK(configure_rtp_info), nullptr);
        }
        gst_object_unref(input);
        monitor("audio_rtp", audio_packets_);
        monitor("audio_encoded", audio_units_);
        monitor_reference("video", video_references_);
        monitor_reference("audio", audio_references_);
    }

    ~Pipeline()
    {
        stop();
        gst_object_unref(value_);
    }

    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    GstElement* get() const
    {
        return value_;
    }

    void start()
    {
        if (gst_element_set_state(value_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            throw std::runtime_error("Cannot start probe");
        }
    }

    std::uint64_t audio_packets() const
    {
        return audio_packets_.load();
    }

    std::uint64_t audio_units() const
    {
        return audio_units_.load();
    }

    std::uint64_t audio_arrivals() const
    {
        return audio_arrivals_.load();
    }

    std::uint64_t audio_source_packets() const
    {
        return audio_source_packets_.load();
    }

    unsigned audio_pads() const
    {
        return audio_pads_.load();
    }

    bool audio_linked_at_added() const
    {
        return audio_linked_at_added_.load();
    }

    std::uint64_t video_references() const
    {
        return video_references_.load();
    }

    std::uint64_t audio_references() const
    {
        return audio_references_.load();
    }

    void stop()
    {
        gst_element_set_state(value_, GST_STATE_NULL);
    }

    void check()
    {
        if (router_.snapshot().link_errors)
        {
            throw std::runtime_error("Explicit RTSP track routing failed");
        }
        auto* bus = gst_element_get_bus(value_);
        auto* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        gst_object_unref(bus);
        if (message)
        {
            GError* error = nullptr;
            gst_message_parse_error(message, &error, nullptr);
            const std::string detail = error ? error->message : "Probe transport error";
            g_clear_error(&error);
            gst_message_unref(message);
            throw std::runtime_error(detail);
        }
    }

  private:
    static void observe_source_pad(GstElement*, GstPad* pad, gpointer data)
    {
        auto* caps = gst_pad_get_current_caps(pad);
        if (!caps)
        {
            return;
        }
        const auto* media = gst_structure_get_string(gst_caps_get_structure(caps, 0), "media");
        if (media && std::string(media) == "audio")
        {
            auto& self = *static_cast<Pipeline*>(data);
            self.audio_pads_.fetch_add(1, std::memory_order_relaxed);
            self.audio_linked_at_added_.store(gst_pad_is_linked(pad), std::memory_order_relaxed);
            gst_pad_add_probe(
                pad, GST_PAD_PROBE_TYPE_BUFFER, count, &self.audio_source_packets_, nullptr);
        }
        gst_caps_unref(caps);
    }

    static void observe_manager(GstElement*, GstElement* manager, gpointer data)
    {
        g_signal_connect(manager, "new-jitterbuffer", G_CALLBACK(observe_jitterbuffer), data);
    }

    static void
    observe_jitterbuffer(GstElement*, GstElement* jitterbuffer, guint, guint, gpointer data)
    {
        auto* pad = gst_element_get_static_pad(jitterbuffer, "sink");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_arrival, data, nullptr);
        gst_object_unref(pad);
    }

    static GstPadProbeReturn count_arrival(GstPad* pad, GstPadProbeInfo*, gpointer data)
    {
        auto* caps = gst_pad_get_current_caps(pad);
        if (caps)
        {
            const auto* media = gst_structure_get_string(gst_caps_get_structure(caps, 0), "media");
            if (media && std::string(media) == "audio")
            {
                static_cast<Pipeline*>(data)->audio_arrivals_.fetch_add(1,
                                                                        std::memory_order_relaxed);
            }
            gst_caps_unref(caps);
        }
        return GST_PAD_PROBE_OK;
    }

    void monitor_reference(const char* name, std::atomic<std::uint64_t>& counter)
    {
        auto* element = gst_bin_get_by_name(GST_BIN(value_), name);
        auto* pad = gst_element_get_static_pad(element, "sink");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_reference, &counter, nullptr);
        gst_object_unref(pad);
        gst_object_unref(element);
    }

    static GstPadProbeReturn count_reference(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (buffer && gst_buffer_get_reference_timestamp_meta(buffer, nullptr))
        {
            static_cast<std::atomic<std::uint64_t>*>(data)->fetch_add(1, std::memory_order_relaxed);
        }
        return GST_PAD_PROBE_OK;
    }

    void monitor(const char* name, std::atomic<std::uint64_t>& counter)
    {
        auto* element = gst_bin_get_by_name(GST_BIN(value_), name);
        auto* pad = gst_element_get_static_pad(element, "src");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count, &counter, nullptr);
        gst_object_unref(pad);
        gst_object_unref(element);
    }

    static GstPadProbeReturn count(GstPad*, GstPadProbeInfo*, gpointer data)
    {
        static_cast<std::atomic<std::uint64_t>*>(data)->fetch_add(1, std::memory_order_relaxed);
        return GST_PAD_PROBE_OK;
    }

    static void configure_rtp_info(GstElement*, GstElement* manager, gpointer)
    {
        g_object_set(manager, "rtcp-sync", 2, nullptr);
    }

    GstElement* value_{};
    rkrobot::GstRtspTrackRouter router_;
    std::atomic<std::uint64_t> audio_packets_{}, audio_units_{};
    std::atomic<std::uint64_t> video_references_{}, audio_references_{};
    std::atomic<std::uint64_t> audio_arrivals_{};
    std::atomic<std::uint64_t> audio_source_packets_{};
    std::atomic<unsigned> audio_pads_{};
    std::atomic<bool> audio_linked_at_added_{};
};

void array(const std::vector<double>& values)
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

void report(const rkrobot::GstAvSyncSnapshot& measured,
            const Options& options,
            const Pipeline& pipeline,
            const rkrobot::GstAvSyncSnapshot& receive_timeline)
{
    const auto& result = measured.content;
    std::cout << std::setprecision(17);
    std::cout << "{\"scope\":\"RTSP decoded flash/tone; excludes browser and physical outputs\","
              << "\"audio\":\"" << (options.opus ? "opus" : "aac")
              << "\",\"expected_ms\":" << options.expected
              << ",\"ntp_sync\":" << (options.ntp_sync ? "true" : "false")
              << ",\"rtp_info\":" << (options.rtp_info ? "true" : "false")
              << ",\"sender_reference_clock\":" << (options.reference_clock ? "true" : "false")
              << ",\"video_frames\":" << measured.video_frames
              << ",\"audio_buffers\":" << measured.audio_buffers
              << ",\"audio_rtp_packets\":" << pipeline.audio_packets()
              << ",\"audio_jitter_arrivals\":" << pipeline.audio_arrivals()
              << ",\"audio_source_packets\":" << pipeline.audio_source_packets()
              << ",\"audio_source_pads\":" << pipeline.audio_pads() << ",\"audio_linked_at_added\":"
              << (pipeline.audio_linked_at_added() ? "true" : "false")
              << ",\"audio_encoded_units\":" << pipeline.audio_units()
              << ",\"video_reference_buffers\":" << pipeline.video_references()
              << ",\"audio_reference_buffers\":" << pipeline.audio_references()
              << ",\"video_missing_reference\":" << measured.video_missing_reference
              << ",\"audio_missing_reference\":" << measured.audio_missing_reference
              << ",\"audio_overlap_buffers\":" << measured.audio_overlap_buffers
              << ",\"maximum_audio_overlap_ms\":" << measured.maximum_audio_overlap_ms
              << ",\"video_markers_ms\":";
    array(result.video_markers_ms);
    std::cout << ",\"audio_markers_ms\":";
    array(result.audio_markers_ms);
    std::cout << ",\"audio_minus_video_ms\":";
    array(result.audio_minus_video_ms);
    std::cout << ",\"receive_timeline_audio_minus_video_ms\":";
    array(receive_timeline.content.audio_minus_video_ms);
    std::cout << ",\"receive_timeline_passed\":"
              << (receive_timeline.content.passed ? "true" : "false");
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
              << ",\"tolerance_ms\":40,\"passed\":" << (result.passed ? "true" : "false") << "}\n";
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(nullptr, nullptr);
    try
    {
        const auto options = parse(argc, argv);
        // Declared first so callbacks are disconnected only after the pipeline stops.
        rkrobot::GstAvSyncMeasurement measurement(
            options.reference_clock ? rkrobot::GstAvTimestampBasis::SenderNtpReference
                                    : rkrobot::GstAvTimestampBasis::RunningTime);
        rkrobot::GstAvSyncMeasurement receive_timeline;
        Pipeline pipeline(options);
        measurement.attach(pipeline.get());
        if (options.reference_clock)
        {
            receive_timeline.attach(pipeline.get());
        }
        pipeline.start();
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(options.seconds);
        while (std::chrono::steady_clock::now() < deadline)
        {
            pipeline.check();
            const auto sample = measurement.snapshot(options.expected, 40);
            if (sample.content.video_markers_ms.size() >= 3
                && sample.content.audio_markers_ms.size() >= 3)
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        pipeline.stop();
        const auto measured = measurement.snapshot(options.expected, 40);
        const auto received =
            options.reference_clock ? receive_timeline.snapshot(options.expected, 40) : measured;
        report(measured, options, pipeline, received);
        return measured.content.passed ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
