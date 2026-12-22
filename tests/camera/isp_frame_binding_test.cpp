#include "isp_frame_binding.hpp"
#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool valid)
{
    if (!valid)
    {
        throw std::runtime_error("Frame binding contract failed");
    }
}

template <class F> void rejects(F action)
{
    try
    {
        action();
    }
    catch (const std::invalid_argument&)
    {
        return;
    }
    throw std::runtime_error("Invalid frame binding accepted");
}
} // namespace

int main()
{
    try
    {
        std::array<std::byte, 28> memory{};
        rkvision::Format format;
        format.width = 4;
        format.height = 4;
        format.fourcc = V4L2_PIX_FMT_NV12;
        format.field = V4L2_FIELD_NONE;
        format.strides = {4};
        format.image_sizes = {24};
        std::vector<rkvision::PlaneView> planes{{memory.data() + 4, 24, 28, 4, 4, -1}};
        auto bound = rkrobot::bind_isp_frame(format, planes, 0);
        require(bound.layout.file_bytes == 24 && bound.image.uv.data == bound.image.y.data + 16);
        require(bound.image.y.data == reinterpret_cast<const std::uint8_t*>(memory.data() + 4));
        rejects(
            [&]
            {
                rkrobot::bind_isp_frame(format, planes, V4L2_BUF_FLAG_ERROR);
            });
        auto bad = planes;
        bad[0].bytes = 23;
        rejects(
            [&]
            {
                rkrobot::bind_isp_frame(format, bad, 0);
            });
        bad = planes;
        bad[0].mapped_size = 27;
        rejects(
            [&]
            {
                rkrobot::bind_isp_frame(format, bad, 0);
            });
        bad = planes;
        bad[0].data_offset = 29;
        rejects(
            [&]
            {
                rkrobot::bind_isp_frame(format, bad, 0);
            });
        bad = planes;
        bad[0].stride = 8;
        rejects(
            [&]
            {
                rkrobot::bind_isp_frame(format, bad, 0);
            });
        auto wrong = format;
        wrong.fourcc = V4L2_PIX_FMT_NV21;
        rejects(
            [&]
            {
                rkrobot::bind_isp_frame(wrong, planes, 0);
            });
        wrong = format;
        wrong.transfer_function = 256;
        rejects(
            [&]
            {
                rkrobot::bind_isp_frame(wrong, planes, 0);
            });
        wrong = format;
        wrong.strides.clear();
        rejects(
            [&]
            {
                rkrobot::bind_isp_frame(wrong, planes, 0);
            });
        format.fourcc = V4L2_PIX_FMT_NV12M;
        format.strides = {4, 4};
        format.image_sizes = {16, 8};
        planes = {{memory.data(), 16, 16, 0, 4, -1}, {memory.data() + 20, 8, 8, 0, 4, -1}};
        bound = rkrobot::bind_isp_frame(format, planes, 0);
        require(bound.layout.planes == 2
                && bound.image.uv.data
                       == reinterpret_cast<const std::uint8_t*>(memory.data() + 20));
        wrong = format;
        wrong.image_sizes[1] = 12;
        bad = planes;
        bad[1].bytes = bad[1].mapped_size = 12;
        rejects(
            [&]
            {
                rkrobot::bind_isp_frame(wrong, bad, 0);
            });
        std::cout << "ISP frame payload/offset/format binding contract passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
