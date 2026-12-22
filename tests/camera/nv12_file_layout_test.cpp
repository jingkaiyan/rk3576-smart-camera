#include "nv12_file_layout.hpp"
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace
{
void check(bool condition)
{
    if (!condition)
    {
        throw std::runtime_error("Layout contract failed");
    }
}

void rejects(const std::function<void()>& action)
{
    try
    {
        action();
    }
    catch (const std::invalid_argument&)
    {
        return;
    }
    throw std::runtime_error("Unsafe layout accepted");
}

v4l2_format format(bool separate)
{
    v4l2_format result{};
    result.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    auto& pixel = result.fmt.pix_mp;
    pixel.width = 1280;
    pixel.height = 720;
    pixel.field = V4L2_FIELD_NONE;
    pixel.pixelformat = separate ? V4L2_PIX_FMT_NV12M : V4L2_PIX_FMT_NV12;
    pixel.num_planes = separate ? 2 : 1;
    pixel.plane_fmt[0].bytesperline = 1280;
    pixel.plane_fmt[0].sizeimage = separate ? 921600 : 1382400;
    pixel.plane_fmt[1].bytesperline = 1344; // NV12M may use independent strides.
    pixel.plane_fmt[1].sizeimage = 1344 * 360;
    pixel.colorspace = V4L2_COLORSPACE_SRGB;
    pixel.xfer_func = V4L2_XFER_FUNC_709;
    pixel.ycbcr_enc = V4L2_YCBCR_ENC_709;
    pixel.quantization = V4L2_QUANTIZATION_FULL_RANGE;
    return result;
}
} // namespace

int main()
{
    try
    {
        for (bool separate : {false, true})
        {
            const auto layout = rkrobot::nv12_file_layout(format(separate));
            check(layout.width == 1280 && layout.height == 720 && layout.uv_offset == 921600);
            check(layout.uv_stride == (separate ? 1344U : 1280U));
            std::ostringstream text;
            rkrobot::write_nv12_file_layout(text, layout);
            std::istringstream input(text.str());
            auto parsed = rkrobot::read_nv12_file_layout(input);
            check(parsed.file_bytes == layout.file_bytes && parsed.encoding == V4L2_YCBCR_ENC_709);
            for (const auto& suffix : {std::string("\n"), std::string("width=2\n")})
            {
                std::istringstream bad(text.str() + suffix);
                rejects(
                    [&]
                    {
                        rkrobot::read_nv12_file_layout(bad);
                    });
            }
            std::istringstream truncated(text.str().substr(0, text.str().size() - 1));
            rejects(
                [&]
                {
                    rkrobot::read_nv12_file_layout(truncated);
                });
        }
        auto pixel_format = format(false);
        auto& pixel = pixel_format.fmt.pix_mp;
        pixel.width = 3840;
        pixel.height = 2160;
        pixel.plane_fmt[0].bytesperline = 3840;
        pixel.plane_fmt[0].sizeimage = 12441600;
        pixel.colorspace = pixel.xfer_func = pixel.ycbcr_enc = 0;
        auto large = rkrobot::nv12_file_layout(pixel_format);
        check(large.file_bytes == 12441600 && large.encoding == 0 && large.transfer == 0);
        pixel.plane_fmt[0].sizeimage += 4096;
        rejects(
            [&]
            {
                rkrobot::nv12_file_layout(pixel_format);
            });
        for (unsigned index = 0; index < 8; ++index)
        {
            auto bad = format(index == 7);
            auto& p = bad.fmt.pix_mp;
            switch (index)
            {
            case 0:
                p.pixelformat = V4L2_PIX_FMT_NV21;
                break;
            case 1:
                p.num_planes = 3;
                break;
            case 2:
                p.width = 1279;
                break;
            case 3:
                p.field = V4L2_FIELD_INTERLACED;
                break;
            case 4:
                p.plane_fmt[0].bytesperline = 1279;
                break;
            case 5:
                bad.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
                break;
            case 6:
                p.plane_fmt[0].sizeimage = 1;
                break;
            case 7:
                p.plane_fmt[0].sizeimage += 64;
                break;
            }
            rejects(
                [&]
                {
                    rkrobot::nv12_file_layout(bad);
                });
        }
        std::istringstream huge(std::string(129, 'x') + '\n');
        rejects(
            [&]
            {
                rkrobot::read_nv12_file_layout(huge);
            });
        std::cout << "NV12/NV12M dimensions, capacities, metadata and manifest contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
