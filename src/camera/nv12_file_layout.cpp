#include "nv12_file_layout.hpp"
#include <array>
#include <istream>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <string>

namespace rkrobot
{
namespace
{
constexpr std::uint64_t max_file_bytes = 128 * 1024 * 1024;
constexpr std::array<const char*, 12> keys{"width",
                                           "height",
                                           "y_stride",
                                           "uv_stride",
                                           "uv_offset",
                                           "file_bytes",
                                           "fourcc",
                                           "planes",
                                           "colorspace",
                                           "transfer",
                                           "encoding",
                                           "quantization"};

std::array<std::uint32_t, 12> values(const Nv12FileLayout& layout)
{
    return {layout.width,
            layout.height,
            layout.y_stride,
            layout.uv_stride,
            layout.uv_offset,
            layout.file_bytes,
            layout.fourcc,
            layout.planes,
            layout.colorspace,
            layout.transfer,
            layout.encoding,
            layout.quantization};
}

// Bounded lines also bound allocation for corrupt/untrusted saved metadata.
std::string line(std::istream& input)
{
    std::string value;
    char character;
    while (input.get(character))
    {
        if (character == '\n')
        {
            return value;
        }
        if (value.size() == 128)
        {
            throw std::invalid_argument("Layout line exceeds 128 bytes");
        }
        value += character;
    }
    throw std::invalid_argument("Incomplete layout line");
}

std::uint32_t integer(const std::string& value)
{
    if (value.empty() || value.size() > 10
        || value.find_first_not_of("0123456789") != std::string::npos)
    {
        throw std::invalid_argument("Layout value must be a uint32 decimal integer");
    }
    const auto result = std::stoull(value);
    if (result > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::invalid_argument("Layout value exceeds uint32");
    }
    return static_cast<std::uint32_t>(result);
}
} // namespace

void validate_nv12_file_layout(const Nv12FileLayout& layout)
{
    const bool contiguous = layout.fourcc == V4L2_PIX_FMT_NV12 && layout.planes == 1;
    const bool separate = layout.fourcc == V4L2_PIX_FMT_NV12M && layout.planes == 2;
    if ((!contiguous && !separate) || layout.width < 2 || layout.width > 8192 || layout.height < 2
        || layout.height > 8192 || layout.width % 2 || layout.height % 2
        || std::uint64_t(layout.width) * layout.height > 32 * 1024 * 1024
        || layout.y_stride < layout.width || layout.uv_stride < layout.width
        || layout.y_stride > 65536 || layout.uv_stride > 65536
        || (contiguous && layout.y_stride != layout.uv_stride))
    {
        throw std::invalid_argument("Unsupported NV12 format, dimensions, planes or strides");
    }
    const auto y_bytes = std::uint64_t(layout.y_stride) * layout.height;
    const auto total = y_bytes + std::uint64_t(layout.uv_stride) * (layout.height / 2);
    if (layout.uv_offset != y_bytes || layout.file_bytes != total || total > max_file_bytes)
    {
        throw std::invalid_argument("Ambiguous vertical padding or invalid single-frame layout");
    }
}

Nv12FileLayout nv12_file_layout(const v4l2_format& format)
{
    if (format.type != V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE)
    {
        throw std::invalid_argument("Only V4L2 multi-planar capture API is supported");
    }
    const auto& pixel = format.fmt.pix_mp;
    if (pixel.field != V4L2_FIELD_NONE || pixel.num_planes < 1 || pixel.num_planes > 2)
    {
        throw std::invalid_argument("Expected progressive NV12 with one or two memory planes");
    }
    const auto& y = pixel.plane_fmt[0];
    const auto& uv = pixel.plane_fmt[pixel.num_planes == 2 ? 1 : 0];
    const auto offset = std::uint64_t(y.bytesperline) * pixel.height;
    const auto bytes =
        std::uint64_t(y.sizeimage) + (pixel.num_planes == 2 ? std::uint64_t(uv.sizeimage) : 0);
    if (offset > max_file_bytes || bytes > max_file_bytes
        || (pixel.num_planes == 2
            && (y.sizeimage != offset
                || uv.sizeimage != std::uint64_t(uv.bytesperline) * (pixel.height / 2))))
    {
        throw std::invalid_argument("Unsupported plane capacities or ambiguous padding");
    }
    Nv12FileLayout result{pixel.width,
                          pixel.height,
                          y.bytesperline,
                          uv.bytesperline,
                          static_cast<std::uint32_t>(offset),
                          static_cast<std::uint32_t>(bytes),
                          pixel.pixelformat,
                          pixel.num_planes,
                          pixel.colorspace,
                          pixel.xfer_func,
                          pixel.ycbcr_enc,
                          pixel.quantization};
    validate_nv12_file_layout(result);
    return result;
}

void write_nv12_file_layout(std::ostream& output, const Nv12FileLayout& layout)
{
    validate_nv12_file_layout(layout);
    output << "RKROBOT_NV12_LAYOUT_V1\n";
    const auto numbers = values(layout);
    for (std::size_t index = 0; index < keys.size(); ++index)
    {
        output << keys[index] << '=' << numbers[index] << '\n';
    }
    if (!output)
    {
        throw std::runtime_error("Cannot write complete NV12 layout");
    }
}

Nv12FileLayout read_nv12_file_layout(std::istream& input)
{
    if (line(input) != "RKROBOT_NV12_LAYOUT_V1")
    {
        throw std::invalid_argument("Unknown layout version");
    }
    std::array<std::uint32_t, 12> numbers{};
    for (std::size_t index = 0; index < keys.size(); ++index)
    {
        const auto text = line(input);
        const std::string prefix = std::string(keys[index]) + '=';
        if (text.compare(0, prefix.size(), prefix) != 0)
        {
            throw std::invalid_argument("Missing, duplicate or out-of-order layout field");
        }
        numbers[index] = integer(text.substr(prefix.size()));
    }
    if (input.peek() != std::char_traits<char>::eof() || input.bad())
    {
        throw std::invalid_argument("Unexpected layout suffix or input failure");
    }
    Nv12FileLayout result{numbers[0],
                          numbers[1],
                          numbers[2],
                          numbers[3],
                          numbers[4],
                          numbers[5],
                          numbers[6],
                          numbers[7],
                          numbers[8],
                          numbers[9],
                          numbers[10],
                          numbers[11]};
    validate_nv12_file_layout(result);
    return result;
}
} // namespace rkrobot
