#include "av_reference_match.hpp"
#include "av_sync_pairing.hpp"
#include "gst_mpp_backend.hpp"
#include <gst/gst.h>
#include <gst/video/video.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace
{
struct Mapping
{
    GstBuffer* buffer;
    GstMapInfo map{};

    explicit Mapping(GstBuffer* value)
        : buffer(value)
    {
        if (!gst_buffer_map(buffer, &map, GST_MAP_READ))
        {
            throw std::runtime_error("Content map failed");
        }
    }

    ~Mapping()
    {
        gst_buffer_unmap(buffer, &map);
    }
};

std::int64_t stamp(GstPad* pad, GstBuffer* buffer)
{
    auto* event = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0);
    if (!event)
    {
        throw std::runtime_error("Decoded segment missing");
    }
    const GstSegment* segment = nullptr;
    gst_event_parse_segment(event, &segment);
    const auto value =
        gst_segment_to_running_time(segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
    gst_event_unref(event);
    if (value == GST_CLOCK_TIME_NONE || value > 60000000000ULL)
    {
        throw std::runtime_error("Content timestamp exceeds the sixty second analysis window");
    }
    return static_cast<std::int64_t>(value);
}

class Reader
{
  public:
    rkrobot::ReferenceTrace trace;

    Reader(const char* path)
    {
        GError* error = nullptr;
        pipeline_ = gst_parse_launch(
            "filesrc name=input ! qtdemux name=d "
            "d. ! queue ! video/x-h265 ! h265parse ! mppvideodec ! videoconvert ! videoscale ! "
            "video/x-raw,format=GRAY8,width=32,height=18 ! "
            "fakesink name=video sync=false async=false signal-handoffs=true "
            "d. ! queue ! audio/mpeg ! aacparse ! faad ! audioconvert ! "
            "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! "
            "fakesink name=audio sync=false async=false signal-handoffs=true",
            &error);
        if (!pipeline_ || error)
        {
            g_clear_error(&error);
            if (pipeline_)
            {
                gst_object_unref(pipeline_);
            }
            throw std::runtime_error("Content decoder graph unavailable");
        }
        auto* file = gst_bin_get_by_name(GST_BIN(pipeline_), "input");
        g_object_set(file, "location", path, nullptr);
        gst_object_unref(file);
        for (const auto* name : {"video", "audio"})
        {
            auto* sink = gst_bin_get_by_name(GST_BIN(pipeline_), name);
            g_signal_connect(sink, "handoff", G_CALLBACK(receive), this);
            gst_object_unref(sink);
        }
    }

    ~Reader()
    {
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        gst_object_unref(pipeline_);
    }

    void run()
    {
        auto* bus = gst_element_get_bus(pipeline_);
        const auto state = gst_element_set_state(pipeline_, GST_STATE_PLAYING);
        auto* message = state == GST_STATE_CHANGE_FAILURE
                            ? nullptr
                            : gst_bus_timed_pop_filtered(
                                  bus,
                                  30 * GST_SECOND,
                                  static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        const bool complete = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
        if (message)
        {
            gst_message_unref(message);
        }
        gst_object_unref(bus);
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        if (!complete || failed_)
        {
            throw std::runtime_error("Complete content decode failed");
        }
    }

  private:
    GstElement* pipeline_{};
    std::atomic<bool> failed_{false};
    unsigned samples_{};
    int previous_sample_{};
    double energy_{};
    std::int64_t window_pts_{};

    static void receive(GstElement* sink, GstBuffer* buffer, GstPad* pad, gpointer data) noexcept
    {
        auto& self = *static_cast<Reader*>(data);
        if (self.failed_)
        {
            return;
        }
        try
        {
            const auto pts = stamp(pad, buffer);
            Mapping view(buffer);
            if (g_str_equal(GST_OBJECT_NAME(sink), "video"))
            {
                if (self.trace.video.size() >= 3600)
                {
                    throw std::runtime_error("Too many video frames");
                }
                auto* caps = gst_pad_get_current_caps(pad);
                GstVideoInfo info{};
                const bool valid = caps && gst_video_info_from_caps(&info, caps);
                if (caps)
                {
                    gst_caps_unref(caps);
                }
                if (!valid || GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_GRAY8
                    || info.width != 32 || info.height != 18)
                {
                    throw std::runtime_error("Unexpected reference luma caps");
                }
                rkrobot::ReferenceVideoFrame frame;
                frame.pts_ns = pts;
                for (unsigned row = 0; row < 18; ++row)
                {
                    std::copy_n(
                        view.map.data + row * info.stride[0], 32, frame.luma.begin() + row * 32);
                }
                self.trace.video.push_back(frame);
                return;
            }
            if (view.map.size % 2)
            {
                throw std::runtime_error("Incomplete PCM sample");
            }
            for (std::size_t i = 0; i < view.map.size / 2; ++i)
            {
                const int sample =
                    static_cast<std::int16_t>(GST_READ_UINT16_LE(view.map.data + i * 2));
                if (!self.samples_)
                {
                    self.window_pts_ = pts + static_cast<std::int64_t>(i * GST_SECOND / 48000);
                }
                const double difference = double(sample - self.previous_sample_) / 32768;
                self.previous_sample_ = sample;
                self.energy_ += difference * difference;
                if (++self.samples_ == 48)
                {
                    if (self.trace.audio.size() >= 60000)
                    {
                        throw std::runtime_error("Too many audio windows");
                    }
                    self.trace.audio.push_back(
                        {self.window_pts_, std::log1p(1000 * std::sqrt(self.energy_ / 48))});
                    self.energy_ = 0;
                    self.samples_ = 0;
                }
            }
        }
        catch (...)
        {
            self.failed_ = true;
        }
    }
};

std::vector<std::int64_t> read_markers(const char* path)
{
    std::ifstream file(path);
    if (!file)
    {
        throw std::runtime_error("Reviewed event file missing");
    }
    std::vector<rkrobot::AvEventPair> pairs;
    std::string line;
    while (std::getline(file, line))
    {
        if (line.empty() || line.front() == '#')
        {
            continue;
        }
        rkrobot::AvEventPair p;
        std::istringstream row(line);
        if (!(row >> p.video.earliest_ns >> p.video.latest_ns >> p.audio.earliest_ns
              >> p.audio.latest_ns))
        {
            throw std::runtime_error("Invalid reviewed event row");
        }
        row >> std::ws;
        if (!row.eof() || pairs.size() == 16)
        {
            throw std::runtime_error("Extra reviewed event fields");
        }
        pairs.push_back(p);
    }
    if (!rkrobot::measure_av_event_pairs(pairs).measured)
    {
        throw std::runtime_error("Invalid reviewed physical events");
    }
    std::vector<std::int64_t> times;
    for (const auto& p : pairs)
    {
        times.push_back(p.audio.earliest_ns + (p.audio.latest_ns - p.audio.earliest_ns) / 2);
    }
    return times;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc != 4)
        {
            throw std::runtime_error("Usage: av_reference_match_probe REFERENCE OUTPUT EVENTS_TSV");
        }
        gst_init(nullptr, nullptr);
        rkrobot::ensure_mpp_color_backend();
        Reader reference(argv[1]), output(argv[2]);
        reference.run();
        output.run();
        if (g_getenv("RKROBOT_REFERENCE_DIAGNOSTICS"))
        {
            for (std::size_t i = 0; i < output.trace.video.size(); i += 25)
            {
                double best = 256;
                std::size_t match = 0;
                for (std::size_t j = 0; j < reference.trace.video.size(); ++j)
                {
                    double error = 0;
                    for (std::size_t pixel = 0; pixel < rkrobot::reference_luma_size; ++pixel)
                    {
                        error += std::abs(int(output.trace.video[i].luma[pixel])
                                          - int(reference.trace.video[j].luma[pixel]));
                    }
                    error /= rkrobot::reference_luma_size;
                    if (error < best)
                    {
                        best = error;
                        match = j;
                    }
                }
                std::cerr << "FRAME_MATCH output=" << i << " reference=" << match << " mae=" << best
                          << " shift_ms="
                          << (output.trace.video[i].pts_ns - reference.trace.video[match].pts_ns)
                                 / 1e6
                          << '\n';
            }
        }
        const auto result =
            rkrobot::match_av_reference(reference.trace, output.trace, read_markers(argv[3]));
        std::cout << std::fixed << std::setprecision(6)
                  << "{\"scope\":\"decoded content correspondence; additional drift relative to "
                     "reference\","
                  << "\"added_tolerance_ms\":30,\"measured\":"
                  << (result.measured ? "true" : "false")
                  << ",\"passed\":" << (result.passed ? "true" : "false") << ",\"reason\":\""
                  << result.reason
                  << "\",\"first_reference_frame\":" << result.first_reference_frame
                  << ",\"video_score\":" << result.video_score
                  << ",\"video_margin\":" << result.video_margin
                  << ",\"luma_error\":" << result.luma_error
                  << ",\"video_time_range_ms\":" << result.video_time_range_ms
                  << ",\"video_shift_ms\":";
        if (result.video_shift_ms)
        {
            std::cout << *result.video_shift_ms;
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"audio_shift_ms\":";
        if (result.audio_shift_ms)
        {
            std::cout << *result.audio_shift_ms;
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"audio_score\":" << result.audio_score << ",\"markers\":[";
        bool first = true;
        for (const auto& m : result.markers)
        {
            if (!first)
            {
                std::cout << ',';
            }
            std::cout << "{\"reference_ms\":" << m.reference_ms
                      << ",\"audio_shift_ms\":" << m.audio_shift_ms
                      << ",\"added_audio_minus_video_ms\":" << m.added_audio_minus_video_ms
                      << ",\"score\":" << m.score << '}';
            first = false;
        }
        std::cout << "]}\n";
        return result.passed ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
