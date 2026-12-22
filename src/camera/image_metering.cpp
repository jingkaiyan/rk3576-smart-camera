#include "image_metering.hpp"
#include <stdexcept>

namespace rkrobot
{
namespace
{
void validate_region(const Nv12ImageView& image, ImageRegion region)
{
    validate_nv12(image);
    if (!region.width || !region.height || (region.x | region.y | region.width | region.height) % 2
        || region.x > image.width || region.y > image.height
        || region.width > image.width - region.x || region.height > image.height - region.y)
    {
        throw std::invalid_argument("Luma ROI must be bounded and 2x2 aligned");
    }
}

unsigned percentile(const LumaDistribution& value, unsigned percent)
{
    const auto rank = (value.pixels * percent + 99) / 100;
    std::uint64_t accumulated = 0;
    for (unsigned code = 0; code < value.histogram.size(); ++code)
    {
        accumulated += value.histogram[code];
        if (accumulated >= rank)
        {
            return code;
        }
    }
    throw std::logic_error("Incomplete luminance histogram");
}
} // namespace

LumaDistribution measure_luma(const Nv12ImageView& image, ImageRegion region)
{
    validate_region(image, region);
    LumaDistribution result;
    result.pixels = std::uint64_t(region.width) * region.height;
    for (unsigned row = 0; row < region.height; ++row)
    {
        const auto* data = image.y.data + (region.y + row) * image.y.stride + region.x;
        for (unsigned col = 0; col < region.width; ++col)
        {
            ++result.histogram[data[col]];
        }
    }
    std::uint64_t sum = 0, dark = 0, bright = 0;
    for (unsigned code = 0; code < result.histogram.size(); ++code)
    {
        sum += code * result.histogram[code];
        if (code <= 16)
        {
            dark += result.histogram[code];
        }
        if (code >= 235)
        {
            bright += result.histogram[code];
        }
    }
    result.mean = double(sum) / result.pixels;
    result.code_le16_fraction = double(dark) / result.pixels;
    result.code_ge235_fraction = double(bright) / result.pixels;
    result.p10 = percentile(result, 10);
    result.median = percentile(result, 50);
    result.p90 = percentile(result, 90);
    return result;
}

std::vector<LumaTile>
measure_luma_grid(const Nv12ImageView& image, ImageRegion region, unsigned columns, unsigned rows)
{
    validate_region(image, region);
    if (!columns || !rows || columns > 32 || rows > 32 || columns > region.width / 2
        || rows > region.height / 2)
    {
        throw std::invalid_argument("Luma grid requires 1..32 nonempty columns and rows");
    }
    std::vector<LumaTile> result;
    result.reserve(columns * rows);
    for (unsigned row = 0; row < rows; ++row)
    {
        const unsigned y0 = 2 * (row * (region.height / 2) / rows);
        const unsigned y1 = 2 * ((row + 1) * (region.height / 2) / rows);
        for (unsigned col = 0; col < columns; ++col)
        {
            const unsigned x0 = 2 * (col * (region.width / 2) / columns);
            const unsigned x1 = 2 * ((col + 1) * (region.width / 2) / columns);
            const ImageRegion tile{region.x + x0, region.y + y0, x1 - x0, y1 - y0};
            result.push_back({tile, measure_luma(image, tile)});
        }
    }
    return result;
}
} // namespace rkrobot
