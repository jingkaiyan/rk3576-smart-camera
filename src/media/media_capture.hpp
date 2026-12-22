#pragma once
#include "media_pipeline.hpp"
#include <gst/gst.h>

namespace rkrobot
{
// 返回由调用者关闭的租约 fd；主机输入不需要租约，返回 -1。
int acquire_camera_lease(const CaptureSettings& settings);
void configure_capture_sources(GstElement* pipeline, const CaptureSettings& settings);
} // namespace rkrobot
