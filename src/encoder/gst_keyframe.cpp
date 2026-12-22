#include "gst_keyframe.hpp"
#include <gst/video/video-event.h>

namespace rkrobot
{
bool request_video_keyframe(GstElement* encoder, guint request_sequence)
{
    if (!encoder)
    {
        return false;
    }
    auto* pad = gst_element_get_static_pad(encoder, "src");
    if (!pad)
    {
        return false;
    }
    const bool accepted = gst_pad_send_event(
        pad,
        gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, request_sequence));
    gst_object_unref(pad);
    return accepted;
}

bool repeat_video_parameters(GstElement* parser)
{
    if (!parser || !g_object_class_find_property(G_OBJECT_GET_CLASS(parser), "config-interval"))
    {
        return false;
    }
    g_object_set(parser, "config-interval", -1, nullptr);
    gint actual = 0;
    g_object_get(parser, "config-interval", &actual, nullptr);
    return actual == -1;
}
} // namespace rkrobot
