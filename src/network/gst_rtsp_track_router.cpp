#include "gst_rtsp_track_router.hpp"

namespace rkrobot
{
GstRtspTrackRouter::~GstRtspTrackRouter()
{
    if (source_)
    {
        g_signal_handler_disconnect(source_, handler_);
        gst_object_unref(source_);
    }
    if (video_)
    {
        gst_object_unref(video_);
    }
    if (audio_)
    {
        gst_object_unref(audio_);
    }
}

bool GstRtspTrackRouter::attach(GstElement* pipeline, RtspAudioCodec codec)
{
    if (source_ || !pipeline || !GST_IS_BIN(pipeline))
    {
        return false;
    }
    auto* source = gst_bin_get_by_name(GST_BIN(pipeline), "input");
    auto* video = gst_bin_get_by_name(GST_BIN(pipeline), "video_input");
    auto* audio = gst_bin_get_by_name(GST_BIN(pipeline), "audio_input");
    auto* video_pad = video ? gst_element_get_static_pad(video, "sink") : nullptr;
    auto* audio_pad = audio ? gst_element_get_static_pad(audio, "sink") : nullptr;
    if (video)
    {
        gst_object_unref(video);
    }
    if (audio)
    {
        gst_object_unref(audio);
    }
    if (!source || !video_pad || !audio_pad)
    {
        if (source)
        {
            gst_object_unref(source);
        }
        if (video_pad)
        {
            gst_object_unref(video_pad);
        }
        if (audio_pad)
        {
            gst_object_unref(audio_pad);
        }
        return false;
    }
    source_ = source;
    video_ = video_pad;
    audio_ = audio_pad;
    codec_ = codec;
    handler_ = g_signal_connect(source_, "pad-added", G_CALLBACK(pad_added), this);
    return true;
}

void GstRtspTrackRouter::pad_added(GstElement*, GstPad* pad, gpointer data) noexcept
{
    auto& self = *static_cast<GstRtspTrackRouter*>(data);
    auto* caps = gst_pad_get_current_caps(pad);
    GstPad* destination = nullptr;
    bool video = false;
    if (caps && gst_caps_get_size(caps) == 1)
    {
        const auto* shape = gst_caps_get_structure(caps, 0);
        const auto* media = gst_structure_get_string(shape, "media");
        const auto* encoding = gst_structure_get_string(shape, "encoding-name");
        if (gst_structure_has_name(shape, "application/x-rtp"))
        {
            if (g_strcmp0(media, "video") == 0 && g_strcmp0(encoding, "H265") == 0)
            {
                destination = self.video_;
                video = true;
            }
            else if (g_strcmp0(media, "audio") == 0
                     && g_strcmp0(encoding,
                                  self.codec_ == RtspAudioCodec::Aac ? "MPEG4-GENERIC" : "OPUS")
                            == 0)
            {
                destination = self.audio_;
            }
        }
    }
    if (caps)
    {
        gst_caps_unref(caps);
    }
    if (!destination)
    {
        self.rejected_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // Caps were classified above. Avoid recursive peer caps queries across two
    // concurrently appearing tracks; downstream CAPS events still negotiate format.
    const auto result = gst_pad_link_full(pad, destination, GST_PAD_LINK_CHECK_HIERARCHY);
    if (result != GST_PAD_LINK_OK)
    {
        self.errors_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    (video ? self.video_count_ : self.audio_count_).fetch_add(1, std::memory_order_relaxed);
}

RtspTrackRouting GstRtspTrackRouter::snapshot() const
{
    return {video_count_.load(), audio_count_.load(), rejected_.load(), errors_.load()};
}
} // namespace rkrobot
