#include "ts_timestamp_mutator.hpp"
#include <gst/gst.h>
#include <chrono>
#include <csignal>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>

namespace
{
volatile std::sig_atomic_t stop_requested = 0;

void request_stop(int)
{
    stop_requested = 1;
}

struct Injection
{
    explicit Injection(int jump, unsigned after_video_pes)
        : mutator(jump, after_video_pes)
    {
    }

    std::mutex mutex;
    rkrobot::TsTimestampMutator mutator;
    bool failed{false};

    void modify(GstBuffer* buffer)
    {
        GstMapInfo map{};
        if (!gst_buffer_map(buffer, &map, GST_MAP_WRITE))
        {
            failed = true;
            return;
        }
        failed = !mutator.process(map.data, map.size) || failed;
        gst_buffer_unmap(buffer, &map);
    }

    static GstPadProbeReturn probe(GstPad*, GstPadProbeInfo* info, gpointer data) noexcept
    {
        auto& self = *static_cast<Injection*>(data);
        try
        {
            std::lock_guard<std::mutex> lock(self.mutex);
            if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST)
            {
                auto* list = gst_buffer_list_make_writable(GST_PAD_PROBE_INFO_BUFFER_LIST(info));
                GST_PAD_PROBE_INFO_DATA(info) = list;
                for (guint index = 0; index < gst_buffer_list_length(list); ++index)
                {
                    self.modify(gst_buffer_list_get_writable(list, index));
                }
            }
            else
            {
                auto* buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
                GST_PAD_PROBE_INFO_DATA(info) = buffer;
                self.modify(buffer);
            }
            return self.failed ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
        }
        catch (...)
        {
            return GST_PAD_PROBE_DROP;
        }
    }
};

struct Pipeline
{
    GstElement* value{};

    ~Pipeline()
    {
        if (value)
        {
            gst_element_set_state(value, GST_STATE_NULL);
            gst_object_unref(value);
        }
    }
};
} // namespace

int main(int argc, char** argv)
{
    gst_init(nullptr, nullptr);
    std::signal(SIGTERM, request_stop);
    std::signal(SIGINT, request_stop);
    try
    {
        std::string input, uri;
        int jump = 3000;
        unsigned after_video_pes = 60;
        for (int index = 1; index < argc; ++index)
        {
            const std::string key = argv[index];
            if (index + 1 >= argc)
            {
                throw std::runtime_error("Missing sender argument");
            }
            const std::string value = argv[++index];
            if (key == "--input")
            {
                input = value;
            }
            else if (key == "--uri")
            {
                uri = value;
            }
            else if (key == "--jump-ms")
            {
                std::size_t used = 0;
                jump = std::stoi(value, &used);
                if (used != value.size())
                {
                    throw std::runtime_error("Invalid jump");
                }
            }
            else if (key == "--after-video-pes")
            {
                std::size_t used = 0;
                const auto selected = std::stoi(value, &used);
                if (used != value.size() || selected < 1 || selected > 600)
                {
                    throw std::runtime_error("PES selection must be between 1 and 600");
                }
                after_video_pes = static_cast<unsigned>(selected);
            }
            else
            {
                throw std::runtime_error("Unknown sender argument");
            }
        }
        if (input.empty() || uri.compare(0, 6, "srt://") != 0)
        {
            throw std::runtime_error("Controlled sender requires input and SRT URI");
        }
        Injection injection(jump, after_video_pes);
        Pipeline pipeline;
        GError* error = nullptr;
        pipeline.value = gst_parse_launch(
            "filesrc name=input ! tsdemux name=reference "
            "reference. ! queue ! video/x-h265 ! h265parse config-interval=-1 ! mux.sink_256 "
            "reference. ! queue ! audio/mpeg ! aacparse ! mux.sink_257 "
            "mpegtsmux name=mux alignment=7 ! identity name=wire_fault ! "
            "srtsink name=transport sync=true poll-timeout=100",
            &error);
        const bool valid = !error && pipeline.value;
        g_clear_error(&error);
        if (!valid)
        {
            throw std::runtime_error("Controlled sender graph unavailable");
        }
        auto* file = gst_bin_get_by_name(GST_BIN(pipeline.value), "input");
        auto* transport = gst_bin_get_by_name(GST_BIN(pipeline.value), "transport");
        g_object_set(file, "location", input.c_str(), nullptr);
        g_object_set(transport, "uri", uri.c_str(), nullptr);
        gst_object_unref(file);
        gst_object_unref(transport);
        auto* element = gst_bin_get_by_name(GST_BIN(pipeline.value), "wire_fault");
        auto* pad = gst_element_get_static_pad(element, "src");
        gst_pad_add_probe(pad,
                          static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER
                                                       | GST_PAD_PROBE_TYPE_BUFFER_LIST),
                          Injection::probe,
                          &injection,
                          nullptr);
        gst_object_unref(pad);
        gst_object_unref(element);
        if (gst_element_set_state(pipeline.value, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            throw std::runtime_error("Controlled sender could not start");
        }
        auto* bus = gst_element_get_bus(pipeline.value);
        bool eos = false, transport_error = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!stop_requested && std::chrono::steady_clock::now() < deadline)
        {
            auto* message = gst_bus_timed_pop_filtered(
                bus,
                100 * GST_MSECOND,
                static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
            if (!message)
            {
                continue;
            }
            eos = GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
            transport_error = GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR;
            gst_message_unref(message);
            break;
        }
        gst_object_unref(bus);
        gst_element_set_state(pipeline.value, GST_STATE_NULL);
        const auto stats = injection.mutator.snapshot();
        std::cout << "{\"jump_ms\":" << jump << ",\"after_video_pes\":" << after_video_pes
                  << ",\"injected\":" << (stats.injected ? "true" : "false")
                  << ",\"before_pts_90k\":" << stats.before_pts
                  << ",\"after_pts_90k\":" << stats.after_pts
                  << ",\"video_pes\":" << stats.video_pes
                  << ",\"invalid_blocks\":" << stats.invalid_blocks
                  << ",\"unsupported_headers\":" << stats.unsupported_headers
                  << ",\"transport_eos\":" << (eos ? "true" : "false")
                  << ",\"transport_error\":" << (transport_error ? "true" : "false")
                  << ",\"mutation_error\":" << (injection.failed ? "true" : "false") << "}\n";
        return eos && !injection.failed && (jump == 0 || stats.injected) ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
