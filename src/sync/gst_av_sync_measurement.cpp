#include "gst_av_sync_measurement.hpp"
#include <gst/video/video.h>
#include <cstring>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace rkrobot
{
namespace
{
std::int64_t running_time(GstBuffer* buffer, GstPad* pad)
{
    auto* event = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0);
    auto stamp = GST_CLOCK_TIME_NONE;
    if (event)
    {
        const GstSegment* segment = nullptr;
        gst_event_parse_segment(event, &segment);
        if (segment && segment->format == GST_FORMAT_TIME
            && GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(buffer)))
        {
            stamp = gst_segment_to_running_time(segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
        }
        gst_event_unref(event);
    }
    return stamp <= static_cast<GstClockTime>(std::numeric_limits<std::int64_t>::max())
               ? static_cast<std::int64_t>(stamp)
               : -1;
}
} // namespace

GstAvSyncMeasurement::~GstAvSyncMeasurement()
{
    if (video_)
    {
        if (video_handler_)
        {
            g_signal_handler_disconnect(video_, video_handler_);
        }
        gst_object_unref(video_);
    }
    if (audio_)
    {
        if (audio_handler_)
        {
            g_signal_handler_disconnect(audio_, audio_handler_);
        }
        gst_object_unref(audio_);
    }
}

void GstAvSyncMeasurement::attach(GstElement* pipeline)
{
    if (video_ || audio_)
    {
        throw std::logic_error("Content observer already attached");
    }
    video_ = gst_bin_get_by_name(GST_BIN(pipeline), "video");
    audio_ = gst_bin_get_by_name(GST_BIN(pipeline), "audio");
    if (!video_ || !audio_)
    {
        throw std::runtime_error("Content observer requires video/audio sinks");
    }
    video_handler_ = g_signal_connect(video_, "handoff", G_CALLBACK(handoff), this);
    audio_handler_ = g_signal_connect(audio_, "handoff", G_CALLBACK(handoff), this);
}

void GstAvSyncMeasurement::handoff(GstElement* sink,
                                   GstBuffer* buffer,
                                   GstPad* pad,
                                   gpointer data) noexcept
{
    auto& self = *static_cast<GstAvSyncMeasurement*>(data);
    std::lock_guard<std::mutex> lock(self.mutex_);
    try
    {
        self.observe(sink, buffer, pad);
    }
    catch (...)
    {
        self.failed_ = true;
    }
}

void GstAvSyncMeasurement::observe(GstElement* sink, GstBuffer* buffer, GstPad* pad)
{
    auto stamp = running_time(buffer, pad);
    if (basis_ == GstAvTimestampBasis::SenderNtpReference)
    {
        const auto* reference = gst_buffer_get_reference_timestamp_meta(buffer, nullptr);
        if (!reference)
        {
            // Before RTCP mapping is available there is no comparable sender clock.
            ++(sink == video_ ? video_missing_reference_ : audio_missing_reference_);
            return;
        }
        if (!reference->reference || gst_caps_get_size(reference->reference) != 1
            || !gst_structure_has_name(gst_caps_get_structure(reference->reference, 0),
                                       "timestamp/x-ntp")
            || reference->timestamp
                   > static_cast<GstClockTime>(std::numeric_limits<std::int64_t>::max()))
        {
            throw std::runtime_error("Expected a valid sender NTP reference timestamp");
        }
        stamp = static_cast<std::int64_t>(reference->timestamp);
    }
    auto* caps = gst_pad_get_current_caps(pad);
    if (!caps)
    {
        throw std::runtime_error("Decoded content caps missing");
    }
    if (sink == video_)
    {
        GstVideoInfo info{};
        GstVideoFrame frame{};
        const bool valid = gst_video_info_from_caps(&info, caps)
                           && GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_GRAY8
                           && info.width >= 32 && info.height >= 32
                           && gst_video_frame_map(&frame, &info, buffer, GST_MAP_READ);
        gst_caps_unref(caps);
        if (!valid)
        {
            throw std::runtime_error("Expected mappable GRAY8 video of at least 32x32");
        }
        const auto* luma = static_cast<const unsigned char*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
        std::uint64_t total = 0;
        for (unsigned row = 0; row < 32; ++row)
        {
            for (unsigned column = 0; column < 32; ++column)
            {
                total += luma[(row + info.height / 2 - 16) * GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0)
                              + column + info.width / 2 - 16];
            }
        }
        gst_video_frame_unmap(&frame);
        content_.video_frame(total / 1024 > 160, stamp);
        ++video_frames_;
        return;
    }
    const auto* shape = gst_caps_get_structure(caps, 0);
    int rate = 0, channels = 0;
    const auto* format = gst_structure_get_string(shape, "format");
    const bool valid = gst_structure_get_int(shape, "rate", &rate)
                       && gst_structure_get_int(shape, "channels", &channels) && rate == 48000
                       && channels == 1 && format && std::strcmp(format, "S16LE") == 0;
    gst_caps_unref(caps);
    GstMapInfo map{};
    if (!valid || !gst_buffer_map(buffer, &map, GST_MAP_READ))
    {
        throw std::runtime_error("Expected mappable 48 kHz mono S16LE audio");
    }
    try
    {
        if (map.size % 2)
        {
            throw std::runtime_error("Incomplete PCM sample");
        }
        if (stamp >= 0)
        {
            if (previous_audio_end_ > stamp)
            {
                ++audio_overlap_buffers_;
                maximum_audio_overlap_ns_ =
                    std::max(maximum_audio_overlap_ns_, previous_audio_end_ - stamp);
            }
            previous_audio_end_ =
                stamp
                + static_cast<std::int64_t>(gst_util_uint64_scale(map.size / 2, GST_SECOND, 48000));
        }
        const bool timestamp_valid = content_.begin_audio_buffer(stamp);
        for (std::size_t index = 0; timestamp_valid && index < map.size / 2; ++index)
        {
            const auto elapsed =
                static_cast<std::int64_t>(gst_util_uint64_scale(index, GST_SECOND, 48000));
            content_.audio_sample(
                static_cast<std::int16_t>(GST_READ_UINT16_LE(map.data + index * 2)),
                stamp < 0 ? -1 : stamp + elapsed);
        }
    }
    catch (...)
    {
        gst_buffer_unmap(buffer, &map);
        throw;
    }
    gst_buffer_unmap(buffer, &map);
    ++audio_buffers_;
}

GstAvSyncSnapshot GstAvSyncMeasurement::snapshot(double expected_ms,
                                                 double tolerance_ms,
                                                 double marker_interval_ms) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (failed_)
    {
        throw std::runtime_error("Decoded content observer failed");
    }
    return {content_.result(expected_ms, tolerance_ms, marker_interval_ms),
            video_frames_,
            audio_buffers_,
            audio_overlap_buffers_,
            static_cast<double>(maximum_audio_overlap_ns_) / 1e6,
            video_missing_reference_,
            audio_missing_reference_};
}
} // namespace rkrobot
