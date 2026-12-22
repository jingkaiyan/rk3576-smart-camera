#include "gst_timestamp_guard.hpp"
#include <limits>
#include <stdexcept>

namespace rkrobot
{
namespace
{
GstPad* sink_pad(GstElement* pipeline, const char* name)
{
    auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), name);
    if (!sink)
    {
        throw std::runtime_error("Timestamp guard sink missing");
    }
    auto* pad = gst_element_get_static_pad(sink, "sink");
    gst_object_unref(sink);
    if (!pad)
    {
        throw std::runtime_error("Timestamp guard pad missing");
    }
    return pad;
}

std::optional<std::int64_t> running_pts(GstBuffer* buffer, GstPad* pad)
{
    std::optional<std::int64_t> result;
    auto* event = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0);
    if (event)
    {
        const GstSegment* segment = nullptr;
        gst_event_parse_segment(event, &segment);
        if (segment && segment->format == GST_FORMAT_TIME
            && GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(buffer)))
        {
            const auto pts =
                gst_segment_to_running_time(segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
            if (pts <= static_cast<GstClockTime>(std::numeric_limits<std::int64_t>::max()))
            {
                result = static_cast<std::int64_t>(pts);
            }
        }
        gst_event_unref(event);
    }
    return result;
}
} // namespace

GstTimestampGuard::~GstTimestampGuard()
{
    if (video_)
    {
        if (video_probe_)
        {
            gst_pad_remove_probe(video_, video_probe_);
        }
        gst_object_unref(video_);
    }
    if (audio_)
    {
        if (audio_probe_)
        {
            gst_pad_remove_probe(audio_, audio_probe_);
        }
        gst_object_unref(audio_);
    }
}

void GstTimestampGuard::attach(GstElement* pipeline)
{
    if (video_ || audio_)
    {
        throw std::logic_error("Timestamp guard already attached");
    }
    video_ = sink_pad(pipeline, "video");
    audio_ = sink_pad(pipeline, "audio");
    video_probe_ = gst_pad_add_probe(video_, GST_PAD_PROBE_TYPE_BUFFER, inspect, this, nullptr);
    audio_probe_ = gst_pad_add_probe(audio_, GST_PAD_PROBE_TYPE_BUFFER, inspect, this, nullptr);
}

GstPadProbeReturn
GstTimestampGuard::inspect(GstPad* pad, GstPadProbeInfo* info, gpointer data) noexcept
{
    auto& self = *static_cast<GstTimestampGuard*>(data);
    try
    {
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        const auto pts = running_pts(buffer, pad);
        std::lock_guard<std::mutex> lock(self.mutex_);
        const auto fault = self.guard_.observe(
            pad == self.audio_, pts, GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT));
        return fault == TimestampFault::None ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
    }
    catch (...)
    {
        return GST_PAD_PROBE_DROP;
    }
}

TimestampGuardSnapshot GstTimestampGuard::snapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return {guard_.fault(), guard_.rejected()};
}
} // namespace rkrobot
