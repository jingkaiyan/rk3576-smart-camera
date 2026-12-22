#pragma once
#include <gst/gst.h>
#include <atomic>
#include <stdexcept>
#include <string>
#include <utility>

namespace rkrobot::test
{
inline void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

class Receiver
{
  public:
    explicit Receiver(bool decode_video = true) : decode_video_(decode_video)
    {
    }

    ~Receiver()
    {
        stop();
    }

    void start()
    {
        stop();
        video = 0;
        audio = 0;
        auto* factory = gst_element_factory_find("mppvideodec");
        const std::string decoder = !decode_video_ ? "identity" : factory ? "mppvideodec" : "avdec_h265";
        if (factory)
        {
            gst_object_unref(factory);
        }
        const std::string graph =
            "srtsrc uri=srt://127.0.0.1:19857?mode=listener&latency=80 ! tsdemux name=d "
            "d. ! queue ! video/x-h265 ! h265parse ! video/x-h265,alignment=au ! " + decoder
            + " ! fakesink name=v sync=false async=false signal-handoffs=true d."
            + " ! queue ! audio/mpeg ! aacparse ! faad ! "
              "fakesink name=a sync=false async=false signal-handoffs=true";
        GError* error = nullptr;
        pipeline_ = gst_parse_launch(graph.c_str(), &error);
        const bool valid = pipeline_ && !error;
        g_clear_error(&error);
        require(valid, "Local receiver graph unavailable");
        for (const auto* name : {"v", "a"})
        {
            auto* sink = gst_bin_get_by_name(GST_BIN(pipeline_), name);
            auto* count = std::string(name) == "v" ? &video : &audio;
            g_signal_connect(sink, "handoff", G_CALLBACK(count_buffer), count);
            gst_object_unref(sink);
        }
        require(gst_element_set_state(pipeline_, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "Local receiver could not start");
    }

    void stop()
    {
        if (pipeline_)
        {
            gst_element_set_state(pipeline_, GST_STATE_NULL);
            gst_object_unref(pipeline_);
            pipeline_ = nullptr;
        }
    }

    bool active() const
    {
        return pipeline_ != nullptr;
    }

    void check()
    {
        auto* bus = gst_element_get_bus(pipeline_);
        auto* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        gst_object_unref(bus);
        if (message)
        {
            GError* error = nullptr;
            gst_message_parse_error(message, &error, nullptr);
            const std::string detail = error ? error->message : "Receiver failed";
            g_clear_error(&error);
            gst_message_unref(message);
            throw std::runtime_error(detail);
        }
    }

    void restart()
    {
        start();
    }

    std::atomic<unsigned> video{0}, audio{0};

  private:
    static void count_buffer(GstElement*, GstBuffer*, GstPad*, gpointer value)
    {
        ++*static_cast<std::atomic<unsigned>*>(value);
    }

    GstElement* pipeline_{};
    bool decode_video_ = true;
};

} // namespace rkrobot::test
