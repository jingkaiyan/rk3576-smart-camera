// Measure the actual encoded access units while the production main path stays live.
#include <gst/gst.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>

struct Counts {
    std::mutex mutex;
    unsigned frames = 0;
    guint64 bytes = 0;
};

static void sample(GstElement*, GstBuffer* buffer, GstPad*, gpointer data)
{
    auto& counts = *static_cast<Counts*>(data);
    std::lock_guard<std::mutex> lock(counts.mutex);
    ++counts.frames;
    counts.bytes += gst_buffer_get_size(buffer);
}

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    if (argc != 6) {
        std::cerr << "usage: mpp_profile_probe device width height fps bps\n";
        return 2;
    }
    const unsigned bps = std::stoul(argv[5]);
    const std::string caps = std::string("video/x-raw,format=NV12,width=") + argv[2] + ",height=" + argv[3];
    std::string graph = std::string("v4l2src io-mode=dmabuf device=") + argv[1] + " ! " + caps
        + " ! videorate drop-only=true ! " + caps + ",framerate=" + argv[4]
        + "/1 ! mpph265enc name=enc bps=" + argv[5] + " gop=" + argv[4]
        + " ! h265parse ! video/x-h265,alignment=au ! fakesink name=count signal-handoffs=true sync=false";
    GError* error = nullptr;
    auto* pipe = gst_parse_launch(graph.c_str(), &error);
    if (error || !pipe) {
        std::cerr << (error ? error->message : "pipeline unavailable") << '\n';
        return 1;
    }
    Counts counts;
    auto* sink = gst_bin_get_by_name(GST_BIN(pipe), "count");
    auto* enc = gst_bin_get_by_name(GST_BIN(pipe), "enc");
    auto* bus = gst_element_get_bus(pipe);
    g_signal_connect(sink, "handoff", G_CALLBACK(sample), &counts);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    bool ok = true;
    for (int second = 1; second <= 12; ++second) {
        auto* msg = gst_bus_timed_pop_filtered(bus, GST_SECOND,
            static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        if (msg) {
            if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
                gchar* debug = nullptr;
                gst_message_parse_error(msg, &error, &debug);
                std::cerr << error->message << " " << (debug ? debug : "") << '\n';
                g_free(debug);
                g_clear_error(&error);
            }
            gst_message_unref(msg);
            ok = false;
            break;
        }
        {
            std::lock_guard<std::mutex> lock(counts.mutex);
            std::cout << second << ',' << counts.frames << ',' << 8 * counts.bytes << std::endl;
            if (second > 2 && !counts.frames) ok = false;
            counts.frames = 0;
            counts.bytes = 0;
        }
        if (second == 6) g_object_set(enc, "bps", bps / 2, nullptr);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(enc);
    gst_object_unref(sink);
    gst_object_unref(pipe);
    return ok ? 0 : 1;
}
