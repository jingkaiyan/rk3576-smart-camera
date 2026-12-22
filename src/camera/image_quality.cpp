#include "image_quality.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace rkrobot
{
namespace
{
void validate_plane(const ImagePlaneView& plane, unsigned width, unsigned rows)
{
    if (!plane.data || plane.stride < width || plane.stride > 65536
        || plane.bytes < (rows - 1) * plane.stride + width)
    {
        throw std::invalid_argument("Truncated or invalid NV12 plane/stride");
    }
}

void validate_interpretation(YuvInterpretation value)
{
    if ((value.matrix != YuvMatrix::Bt601 && value.matrix != YuvMatrix::Bt709)
        || (value.range != YuvRange::Full && value.range != YuvRange::Limited))
    {
        throw std::invalid_argument("Unsupported YUV interpretation");
    }
}

std::array<double, 3> rgb(unsigned y, unsigned cb, unsigned cr, YuvInterpretation value)
{
    const double kr = value.matrix == YuvMatrix::Bt601 ? 0.299 : 0.2126;
    const double kb = value.matrix == YuvMatrix::Bt601 ? 0.114 : 0.0722;
    const bool limited = value.range == YuvRange::Limited;
    const double luma = (double(y) - (limited ? 16 : 0)) * (limited ? 255.0 / 219 : 1);
    const double u = (double(cb) - 128) * (limited ? 255.0 / 224 : 1);
    const double v = (double(cr) - 128) * (limited ? 255.0 / 224 : 1);
    const double red = luma + 2 * (1 - kr) * v;
    const double blue = luma + 2 * (1 - kb) * u;
    const double green = (luma - kr * red - kb * blue) / (1 - kr - kb);
    return {red, green, blue};
}

std::array<double, 3>
rgb_at(const Nv12ImageView& image, unsigned x, unsigned y, YuvInterpretation value)
{
    const auto offset = (y / 2) * image.uv.stride + (x / 2) * 2;
    return rgb(image.y.data[y * image.y.stride + x],
               image.uv.data[offset],
               image.uv.data[offset + 1],
               value);
}

struct ErrorAccumulator
{
    std::uint64_t samples{}, changed{};
    double sum{}, absolute_sum{}, squared_sum{};
    unsigned maximum{};

    void add(unsigned reference, unsigned candidate)
    {
        const int difference = int(candidate) - int(reference);
        const auto absolute = static_cast<unsigned>(std::abs(difference));
        ++samples;
        changed += difference != 0;
        sum += difference;
        absolute_sum += absolute;
        squared_sum += difference * difference;
        maximum = std::max(maximum, absolute);
    }

    ImageCodeError finish() const
    {
        const double count = static_cast<double>(samples);
        const double mse = squared_sum / count;
        return {samples,
                sum / count,
                absolute_sum / count,
                mse,
                maximum,
                changed / count,
                mse == 0 ? std::nullopt
                         : std::optional<double>(10 * std::log10(255.0 * 255 / mse))};
    }
};
} // namespace

void validate_nv12(const Nv12ImageView& image)
{
    if (image.width < 2 || image.height < 2 || image.width > 8192 || image.height > 8192
        || image.width % 2 || image.height % 2
        || std::uint64_t(image.width) * image.height > 33554432)
    {
        throw std::invalid_argument("NV12 requires bounded, even image dimensions");
    }
    validate_plane(image.y, image.width, image.height);
    validate_plane(image.uv, image.width, image.height / 2);
}

NeutralPatchStatistics measure_neutral_patch(const Nv12ImageView& image,
                                             ImageRegion region,
                                             YuvInterpretation interpretation)
{
    // Reuse the validated ROI/interpretation and luma statistics contract.
    const auto statistics = measure_nv12(image, region, interpretation);
    NeutralPatchStatistics result;
    result.pixels = statistics.pixels;
    result.luma_stddev = statistics.y_stddev;
    std::array<double, 3> sums{};
    for (unsigned row = region.y; row < region.y + region.height; ++row)
    {
        for (unsigned column = region.x; column < region.x + region.width; ++column)
        {
            const auto channels = rgb_at(image, column, row, interpretation);
            const auto bounds = std::minmax_element(channels.begin(), channels.end());
            const bool low = *bounds.first < 24;
            const bool high = *bounds.second > 247;
            result.low_channel_pixels += low;
            result.high_channel_pixels += high;
            if (low || high)
            {
                continue;
            }
            ++result.eligible_pixels;
            for (std::size_t channel = 0; channel < sums.size(); ++channel)
            {
                sums[channel] += channels[channel];
            }
        }
    }
    if (result.eligible_pixels >= 256 && result.eligible_pixels * 10 >= result.pixels * 9
        && result.luma_stddev <= 12)
    {
        const auto bounds = std::minmax_element(sums.begin(), sums.end());
        const double mean = (sums[0] + sums[1] + sums[2]) / 3;
        result.ratios = NeutralPatchRatios{
            sums[0] / sums[1], sums[2] / sums[1], (*bounds.second - *bounds.first) / mean};
    }
    return result;
}

Nv12Comparison
compare_nv12(const Nv12ImageView& reference, const Nv12ImageView& candidate, ImageRegion region)
{
    validate_nv12(reference);
    validate_nv12(candidate);
    if (reference.width != candidate.width || reference.height != candidate.height
        || region.width < 2 || region.height < 2 || region.x % 2 || region.y % 2 || region.width % 2
        || region.height % 2 || region.width > reference.width || region.height > reference.height
        || region.x > reference.width - region.width || region.y > reference.height - region.height)
    {
        throw std::invalid_argument("Comparison requires equal dimensions and an even aligned ROI");
    }
    ErrorAccumulator y, cb, cr;
    for (unsigned row = region.y; row < region.y + region.height; ++row)
    {
        for (unsigned column = region.x; column < region.x + region.width; ++column)
        {
            y.add(reference.y.data[row * reference.y.stride + column],
                  candidate.y.data[row * candidate.y.stride + column]);
        }
    }
    for (unsigned row = region.y / 2; row < (region.y + region.height) / 2; ++row)
    {
        for (unsigned column = region.x; column < region.x + region.width; column += 2)
        {
            cb.add(reference.uv.data[row * reference.uv.stride + column],
                   candidate.uv.data[row * candidate.uv.stride + column]);
            cr.add(reference.uv.data[row * reference.uv.stride + column + 1],
                   candidate.uv.data[row * candidate.uv.stride + column + 1]);
        }
    }
    return {y.finish(), cb.finish(), cr.finish()};
}

ImageQualityStatistics measure_nv12(const Nv12ImageView& image,
                                    ImageRegion region,
                                    std::optional<YuvInterpretation> interpretation)
{
    validate_nv12(image);
    if (region.width < 2 || region.height < 2 || region.width > image.width
        || region.height > image.height || region.x > image.width - region.width
        || region.y > image.height - region.height)
    {
        throw std::invalid_argument("Image ROI must be at least 2x2 and inside the image");
    }
    if (interpretation)
    {
        validate_interpretation(*interpretation);
    }
    ImageQualityStatistics result;
    result.pixels = std::uint64_t(region.width) * region.height;
    double sum_y = 0, sum_y2 = 0, sum_cb = 0, sum_cr = 0, gradient = 0;
    std::uint64_t low = 0, high = 0, clipped = 0;
    std::array<double, 3> channels{};
    for (unsigned row = region.y; row < region.y + region.height; ++row)
    {
        for (unsigned column = region.x; column < region.x + region.width; ++column)
        {
            const double y = image.y.data[row * image.y.stride + column];
            const auto uv = (row / 2) * image.uv.stride + (column / 2) * 2;
            sum_y += y;
            sum_y2 += y * y;
            sum_cb += image.uv.data[uv];
            sum_cr += image.uv.data[uv + 1];
            low += y <= 16;
            high += y >= 235;
            if (column + 1 < region.x + region.width && row + 1 < region.y + region.height)
            {
                const double dx = image.y.data[row * image.y.stride + column + 1] - y;
                const double dy = image.y.data[(row + 1) * image.y.stride + column] - y;
                gradient += dx * dx + dy * dy;
            }
            if (interpretation)
            {
                const auto values = rgb_at(image, column, row, *interpretation);
                for (unsigned channel = 0; channel < 3; ++channel)
                {
                    clipped += values[channel] < 0 || values[channel] > 255;
                    channels[channel] += std::clamp(values[channel], 0.0, 255.0);
                }
            }
        }
    }
    const double count = static_cast<double>(result.pixels);
    result.y_mean = sum_y / count;
    result.y_stddev = std::sqrt(std::max(0.0, sum_y2 / count - result.y_mean * result.y_mean));
    result.cb_mean = sum_cb / count;
    result.cr_mean = sum_cr / count;
    result.y_code_le16_fraction = low / count;
    result.y_code_ge235_fraction = high / count;
    result.luma_gradient_energy = gradient / (double(region.width - 1) * (region.height - 1));
    if (interpretation)
    {
        result.rgb = RgbStatistics{
            channels[0] / count, channels[1] / count, channels[2] / count, clipped / (count * 3)};
    }
    return result;
}

std::vector<std::uint8_t> render_nv12_rgb(const Nv12ImageView& image,
                                          YuvInterpretation interpretation)
{
    validate_nv12(image);
    validate_interpretation(interpretation);
    std::vector<std::uint8_t> output(std::size_t(image.width) * image.height * 3);
    for (unsigned row = 0; row < image.height; ++row)
    {
        for (unsigned column = 0; column < image.width; ++column)
        {
            const auto values = rgb_at(image, column, row, interpretation);
            const auto offset = (std::size_t(row) * image.width + column) * 3;
            for (unsigned channel = 0; channel < 3; ++channel)
            {
                output[offset + channel] =
                    static_cast<std::uint8_t>(std::lround(std::clamp(values[channel], 0.0, 255.0)));
            }
        }
    }
    return output;
}
} // namespace rkrobot
