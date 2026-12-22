#pragma once
#include <gst/gst.h>

namespace rkrobot
{
// Takes ownership of one raw sample. Caller owns the returned JPEG sample.
GstSample* encode_snapshot(GstSample* input, bool& hardware, bool prefer_hardware = true);
} // namespace rkrobot
