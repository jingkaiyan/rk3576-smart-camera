#include "snapshot_encoder.hpp"
#include "dma_color.hpp"
#include "jpeg_format.hpp"
#include "gst_thread_policy.hpp"
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <memory>
#include <stdexcept>

namespace rkrobot
{
namespace
{
using Sample = std::unique_ptr<GstSample, decltype(&gst_sample_unref)>;

struct Job
{
    GstElement *pipeline{}, *src{}, *sink{};

    ~Job()
    {
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
        }
        if (src)
        {
            gst_object_unref(src);
        }
        if (sink)
        {
            gst_object_unref(sink);
        }
        if (pipeline)
        {
            gst_object_unref(pipeline);
        }
    }
};

GstSample* encode(GstSample* raw, bool hw)
{
    Job job;
    std::string graph = "appsrc name=frame format=time ! ";
    if (hw)
    {
        graph += "mppjpegenc q-factor=90 allow-unaligned-vstride=true";
    }
    else
    {
        graph += "videoconvert ! video/x-raw,format=RGB ! videoconvert ! " + jpeg_input_caps()
                 + " ! jpegenc quality=90 snapshot=true";
    }
    graph += " ! appsink name=encoded sync=false max-buffers=1 enable-last-sample=false";
    GError* error = nullptr;
    job.pipeline = gst_parse_launch(graph.c_str(), &error);
    if (error || !job.pipeline)
    {
        g_clear_error(&error);
        return nullptr;
    }
    job.src = gst_bin_get_by_name(GST_BIN(job.pipeline), "frame");
    job.sink = gst_bin_get_by_name(GST_BIN(job.pipeline), "encoded");
    if (!job.src || !job.sink)
    {
        return nullptr;
    }
    threads::bind_tasks(job.pipeline, threads::Role::Snapshot);
    gst_app_src_set_caps(GST_APP_SRC(job.src), gst_sample_get_caps(raw));
    if (gst_element_set_state(job.pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    {
        return nullptr;
    }
    // Only duplicate metadata, not pixels. This job has its own time origin.
    auto* b = gst_buffer_copy(gst_sample_get_buffer(raw));
    if (!b)
    {
        return nullptr;
    }
    GST_BUFFER_PTS(b) = 0;
    GST_BUFFER_DTS(b) = GST_CLOCK_TIME_NONE;
    if (gst_app_src_push_buffer(GST_APP_SRC(job.src), b) != GST_FLOW_OK)
    {
        return nullptr;
    }
    gst_app_src_end_of_stream(GST_APP_SRC(job.src));
    return gst_app_sink_try_pull_sample(GST_APP_SINK(job.sink), GST_SECOND);
}
} // namespace

GstSample* encode_snapshot(GstSample* input, bool& hardware, bool prefer_hardware)
{
    Sample raw(input, gst_sample_unref);
    hardware = false;
    GstVideoInfo info{};
    if (!input || !gst_sample_get_buffer(input) || !gst_sample_get_caps(input)
        || !gst_video_info_from_caps(&info, gst_sample_get_caps(input)))
    {
        return nullptr;
    }
    if (prefer_hardware && info.width == 3840 && info.height == 2160
        && GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_NV12)
    {
        try
        {
            DmaColor stage;
            if (stage.process(gst_sample_get_buffer(input), info))
            {
                if (auto* b = stage.jpeg_input())
                {
                    auto* caps = gst_caps_from_string(
                        "video/x-raw,format=NV12,width=3840,height=2160,framerate=1/"
                        "1,colorimetry=1:4:5:4");
                    auto* converted = gst_sample_new(b, caps, nullptr, nullptr);
                    gst_caps_unref(caps);
                    gst_buffer_unref(b);
                    // IM_SYNC has completed. Return the camera lease before JPEG or file I/O.
                    raw.reset(converted);
                    if (auto* encoded = encode(raw.get(), true))
                    {
                        hardware = true;
                        return encoded;
                    }
                }
            }
        }
        catch (const std::runtime_error& ex)
        {
            g_warning("Snapshot DMA unavailable: %s", ex.what());
        }
    }
    return encode(raw.get(), false);
}
} // namespace rkrobot
