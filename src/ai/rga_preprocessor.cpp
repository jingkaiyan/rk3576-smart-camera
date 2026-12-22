#include "rga_preprocessor.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>
#if RKROBOT_HAS_RGA
#include <im2d.hpp>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#endif

namespace rkrobot
{
namespace
{
struct RangeTables
{
    std::array<unsigned char, 256> y{}, uv{};

    RangeTables()
    {
        for (int i = 0; i < 256; ++i)
        {
            y[i] = static_cast<unsigned char>(16 + std::lround(i * 219.0 / 255));
            uv[i] = static_cast<unsigned char>(128 + std::lround((i - 128) * 224.0 / 255));
        }
    }
};
#if RKROBOT_HAS_RGA && defined(__aarch64__)
void normalize_row(unsigned char* target,
                   const unsigned char* source,
                   int width,
                   bool chroma,
                   const std::array<unsigned char, 256>& table)
{
    const auto factor = vdup_n_u8(chroma ? 224 : 219);
    const auto bias = vdupq_n_u16(chroma ? 4095 : 127);
    const auto divide255 = [](uint16x8_t value)
    {
        return vshrq_n_u16(vaddq_u16(vaddq_u16(value, vdupq_n_u16(1)), vshrq_n_u16(value, 8)), 8);
    };
    int col = 0;
    for (; col + 16 <= width; col += 16)
    {
        const auto pixels = vld1q_u8(source + col);
        const auto low = divide255(vaddq_u16(vmull_u8(vget_low_u8(pixels), factor), bias));
        const auto high = divide255(vaddq_u16(vmull_u8(vget_high_u8(pixels), factor), bias));
        auto result = vcombine_u8(vmovn_u16(low), vmovn_u16(high));
        if (!chroma)
        {
            result = vaddq_u8(result, vdupq_n_u8(16));
        }
        vst1q_u8(target + col, result);
    }
    for (; col < width; ++col)
    {
        target[col] = table[source[col]];
    }
}
#endif
} // namespace

struct RgaPreprocessor::Impl
{
    int side;

    explicit Impl(int size)
        : side(size),
          rgb(size * size * 3, 0)
    {
    }

    std::vector<unsigned char> staging;
    std::vector<unsigned char> rgb;
#if RKROBOT_HAS_RGA
    // IM_SYNC completes before either CPU reuse or teardown. Release imported
    // handles before resizing/freeing their backing memory.
    rga_buffer_handle_t input{}, output{};

    void prepare(std::size_t bytes)
    {
        if (bytes != staging.size())
        {
            if (input) releasebuffer_handle(input);
            input = 0;
            staging.resize(bytes);
        }
        if (!input)
            input = importbuffer_virtualaddr(staging.data(), static_cast<int>(bytes));
        if (!output)
            output = importbuffer_virtualaddr(rgb.data(), static_cast<int>(rgb.size()));
        if (!input || !output)
            throw std::runtime_error("Cannot import RGA preprocessing buffers");
    }

    ~Impl()
    {
        if (output) releasebuffer_handle(output);
        if (input) releasebuffer_handle(input);
    }
#endif
};

RgaPreprocessor::RgaPreprocessor(int output_size)
{
    if (output_size < 320 || output_size > 640 || output_size % 32)
    {
        throw std::invalid_argument("Invalid RGA output size");
    }
    impl_ = std::make_unique<Impl>(output_size);
}

RgaPreprocessor::~RgaPreprocessor() = default;

const unsigned char* RgaPreprocessor::convert(const Nv12FrameView& frame)
{
    if (!frame.y || !frame.uv || frame.width <= 0 || frame.height <= 0 || frame.width > 4096
        || frame.height > 4096 || frame.width % 2 || frame.height % 2
        || frame.y_stride < frame.width || frame.uv_stride < frame.width)
    {
        throw std::invalid_argument("Invalid NV12 plane layout for RGA");
    }
#if RKROBOT_HAS_RGA
    const int pitch = (frame.width + 15) & ~15;
    const std::size_t y_size = pitch * frame.height;
    impl_->prepare(y_size * 3 / 2);
    static const RangeTables ranges;
    // Board librga 1.10.1 lacks BT709-full CSC. Normalize ranges while packing
    // the planes; RGA still performs the resize and BT709 matrix conversion.
    const bool normalize_range = frame.bt709 && frame.full_range;
    const auto copy_row = [normalize_range](unsigned char* target,
                                            const unsigned char* source,
                                            int width,
                                            bool chroma,
                                            const std::array<unsigned char, 256>& table)
    {
        if (!normalize_range)
        {
            std::memcpy(target, source, width);
            return;
        }
#if defined(__aarch64__)
        normalize_row(target, source, width, chroma, table);
#else
        (void)chroma;
        for (int col = 0; col < width; ++col)
        {
            target[col] = table[source[col]];
        }
#endif
    };
    for (int row = 0; row < frame.height; ++row)
    {
        copy_row(impl_->staging.data() + row * pitch,
                 frame.y + row * frame.y_stride,
                 frame.width,
                 false,
                 ranges.y);
    }
    for (int row = 0; row < frame.height / 2; ++row)
    {
        copy_row(impl_->staging.data() + y_size + row * pitch,
                 frame.uv + row * frame.uv_stride,
                 frame.width,
                 true,
                 ranges.uv);
    }
    auto src = wrapbuffer_handle_t(impl_->input, frame.width, frame.height, pitch, frame.height,
                                   RK_FORMAT_YCbCr_420_SP);
    const int side = impl_->side;
    auto dst = wrapbuffer_handle_t(impl_->output, side, side, side, side, RK_FORMAT_RGB_888);
    const int mode = frame.bt709        ? IM_YUV_TO_RGB_BT709_LIMIT
                     : frame.full_range ? IM_YUV_TO_RGB_BT601_FULL
                                        : IM_YUV_TO_RGB_BT601_LIMIT;
    src.color_space_mode = mode;
    // The legacy YUV-to-RGB API consumes the mode from the destination.
    dst.color_space_mode = mode;
    const double scale = double(side) / std::max(frame.width, frame.height);
    const int width = static_cast<int>(frame.width * scale + .5);
    const int height = static_cast<int>(frame.height * scale + .5);
    // Black border is explicit and stable even if input geometry changes.
    std::fill(impl_->rgb.begin(), impl_->rgb.end(), 0);
    const im_rect source{0, 0, frame.width, frame.height};
    const im_rect target{(side - width) / 2, (side - height) / 2, width, height};
    const auto status = improcess(src, dst, {}, source, target, {}, -1, nullptr, nullptr, IM_SYNC);
    if (status != IM_STATUS_SUCCESS)
    {
        throw std::runtime_error("RGA resize/CSC failed: " + std::to_string(status));
    }
    return impl_->rgb.data();
#else
    throw std::runtime_error("RGA preprocessing is available only in the board build");
#endif
}
} // namespace rkrobot
