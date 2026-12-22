#pragma once
#include "camera_capture.hpp"
#include "image_quality.hpp"
#include "nv12_file_layout.hpp"

namespace rkrobot
{
struct BoundIspFrame
{
    Nv12FileLayout layout;
    Nv12ImageView image;
};

// Borrowed views: caller must retain the CameraSession Frame lease until done.
// Reject error flags, padding ambiguity and mismatched negotiated/DQBUF sizes.
BoundIspFrame bind_isp_frame(const rkvision::Format& format,
                             const std::vector<rkvision::PlaneView>& planes,
                             std::uint32_t flags);
} // namespace rkrobot
