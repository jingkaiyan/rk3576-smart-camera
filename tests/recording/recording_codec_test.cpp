// Verify the production MP4 mux with a synthetic AAC track, or check the Qt
// demux/parser/MPP chain headlessly without opening a display plane.
#include "media_pipeline.hpp"
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <fcntl.h>
#include <unistd.h>
#include <iostream>
#include <atomic>

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    if (argc != 3)
    {
        return 2;
    }
    const bool mux = std::string(argv[1]) == "mux";
    int fd = open(argv[2], mux ? O_CREAT | O_EXCL | O_WRONLY : O_RDONLY, 0600);
    if (fd < 0)
    {
        return 2;
    }
    const rkrobot::EncodedCapture inputs{
        "appsrc name=au format=time "
        "caps=video/x-h265,stream-format=byte-stream,alignment=au,framerate=60/1 ! h265parse ! ",
        "audiotestsrc wave=sine num-buffers=144 samplesperbuffer=1000 ! "
        "audio/x-raw,format=S16LE,rate=48000,channels=1 ! voaacenc bitrate=64000 ! aacparse ! "
        "audio/mpeg,mpegversion=4,stream-format=raw ! ",
        ""};
    auto graph =
        mux ? rkrobot::recording_mux_graph(inputs, true, true, fd)
            : "fdsrc fd=" + std::to_string(fd)
                  + " ! qtdemux name=demux demux.video_0 ! "
                    "queue max-size-buffers=8 max-size-bytes=0 max-size-time=0 ! parsebin ! "
                    "mppvideodec ! fakesink name=out signal-handoffs=true sync=false async=false";
    GError* error = nullptr;
    auto* pipe = gst_parse_launch(graph.c_str(), &error);
    if (error || !pipe)
    {
        std::cerr << (error ? error->message : "graph") << std::endl;
        return 2;
    }
    std::atomic<unsigned> count{};
    if (!mux)
    {
        auto* out = gst_bin_get_by_name(GST_BIN(pipe), "out");
        g_signal_connect(out,
                         "handoff",
                         G_CALLBACK(+[](GstElement*, GstBuffer*, GstPad*, gpointer data)
                                    {
                                        ++*static_cast<std::atomic<unsigned>*>(data);
                                    }),
                         &count);
        gst_object_unref(out);
    }
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    if (mux)
    {
        auto* source = gst_bin_get_by_name(GST_BIN(pipe), "au");
        for (unsigned i = 0; i < 180; ++i)
        {
            char path[40];
            std::snprintf(path, sizeof(path), "clip/%02u.au", i % 60);
            gchar* data = nullptr;
            gsize size{};
            if (!g_file_get_contents(path, &data, &size, nullptr))
            {
                return 2;
            }
            auto* b = gst_buffer_new_wrapped(data, size);
            GST_BUFFER_DURATION(b) = GST_SECOND / 60;
            GST_BUFFER_PTS(b) = GST_BUFFER_DTS(b) = i * GST_SECOND / 60;
            if (i % 60)
            {
                GST_BUFFER_FLAG_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
            }
            if (gst_app_src_push_buffer(GST_APP_SRC(source), b) != GST_FLOW_OK)
            {
                return 2;
            }
        }
        gst_app_src_end_of_stream(GST_APP_SRC(source));
        gst_object_unref(source);
    }
    auto* bus = gst_element_get_bus(pipe);
    auto* result = gst_bus_timed_pop_filtered(
        bus, 40 * GST_SECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    bool ok = result && GST_MESSAGE_TYPE(result) == GST_MESSAGE_EOS;
    if (result && !ok)
    {
        gst_message_parse_error(result, &error, nullptr);
        std::cerr << error->message << std::endl;
        g_clear_error(&error);
    }
    if (result)
    {
        gst_message_unref(result);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    close(fd);
    std::cout << "EOS=" << ok << " decoded=" << count.load() << std::endl;
    return ok && (mux || count.load() > 0) ? 0 : 1;
}
