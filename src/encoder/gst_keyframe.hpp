#pragma once
#include <gst/gst.h>

namespace rkrobot
{
// Caller owns a live element reference. Accepted is not proof of an emitted IDR;
// verify the output bitstream separately. This does not restart the encoder.
bool request_video_keyframe(GstElement* encoder, guint request_sequence);
bool repeat_video_parameters(GstElement* parser);
} // namespace rkrobot
