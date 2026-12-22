#pragma once
#include <cstdint>
#include <iosfwd>
#include <linux/videodev2.h>

namespace rkrobot
{
// Candidate layout for one file made by concatenating visible V4L2 planes.
// G_FMT alone cannot verify DQBUF bytesused/data_offset or bind this to a frame.
struct Nv12FileLayout
{
    std::uint32_t width{}, height{}, y_stride{}, uv_stride{}, uv_offset{}, file_bytes{};
    std::uint32_t fourcc{}, planes{}, colorspace{}, transfer{}, encoding{}, quantization{};
};

// Only progressive, exact-height NV12/NV12M is supported; ambiguous padding fails.
Nv12FileLayout nv12_file_layout(const v4l2_format& format);
void validate_nv12_file_layout(const Nv12FileLayout& layout);
void write_nv12_file_layout(std::ostream& output, const Nv12FileLayout& layout);
Nv12FileLayout read_nv12_file_layout(std::istream& input);
} // namespace rkrobot
