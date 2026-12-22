#include "jpeg_format.hpp"
#include <gst/video/video-color.h>
#include <stdexcept>

namespace rkrobot
{
std::string jpeg_input_caps()
{
    GstVideoColorimetry color{};
    color.range = GST_VIDEO_COLOR_RANGE_0_255;
    color.matrix = GST_VIDEO_COLOR_MATRIX_BT601;
    color.transfer = GST_VIDEO_TRANSFER_BT709;
    color.primaries = GST_VIDEO_COLOR_PRIMARIES_SMPTE170M;
    auto* text = gst_video_colorimetry_to_string(&color);
    if (!text)
    {
        throw std::runtime_error("JPEG colorimetry could not be configured");
    }
    const std::string caps = std::string("video/x-raw,format=I420,colorimetry=(string)") + text;
    g_free(text);
    return caps;
}
} // namespace rkrobot
