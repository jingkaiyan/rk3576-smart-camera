#include "isp_frame_binding.hpp"
#include <stdexcept>

namespace rkrobot
{
BoundIspFrame bind_isp_frame(const rkvision::Format& format,
                             const std::vector<rkvision::PlaneView>& planes,
                             std::uint32_t flags)
{
    if ((flags & V4L2_BUF_FLAG_ERROR) || format.ycbcr_encoding > 255 || format.quantization > 255
        || format.transfer_function > 255 || planes.empty() || planes.size() > 2
        || planes.size() != format.strides.size() || planes.size() != format.image_sizes.size())
    {
        throw std::invalid_argument("Invalid ISP frame flags or plane count");
    }
    v4l2_format raw{};
    raw.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    auto& p = raw.fmt.pix_mp;
    p.width = format.width;
    p.height = format.height;
    p.pixelformat = format.fourcc;
    p.field = format.field;
    p.colorspace = format.colorspace;
    p.ycbcr_enc = format.ycbcr_encoding;
    p.quantization = format.quantization;
    p.xfer_func = format.transfer_function;
    p.num_planes = static_cast<__u8>(planes.size());
    for (std::size_t i = 0; i < planes.size(); ++i)
    {
        const auto& plane = planes[i];
        if (!plane.data || plane.stride != format.strides[i] || plane.bytes != format.image_sizes[i]
            || plane.data_offset > plane.mapped_size
            || plane.bytes > plane.mapped_size - plane.data_offset)
        {
            throw std::invalid_argument("DQBUF payload does not match negotiated ISP plane");
        }
        p.plane_fmt[i].bytesperline = format.strides[i];
        p.plane_fmt[i].sizeimage = format.image_sizes[i];
    }
    const auto layout = nv12_file_layout(raw);
    const auto* y = reinterpret_cast<const std::uint8_t*>(planes[0].data);
    const auto* uv = planes.size() == 2 ? reinterpret_cast<const std::uint8_t*>(planes[1].data)
                                        : y + layout.uv_offset;
    Nv12ImageView image{layout.width,
                        layout.height,
                        {y, layout.uv_offset, layout.y_stride},
                        {uv, layout.file_bytes - layout.uv_offset, layout.uv_stride}};
    validate_nv12(image);
    return {layout, image};
}
} // namespace rkrobot
