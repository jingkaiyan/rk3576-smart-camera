#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace rkrobot
{
struct ImagePlaneView
{
    const std::uint8_t* data{};
    std::size_t bytes{};
    std::size_t stride{};
};

// Views exclude any buffer data_offset. Chroma is NV12 UV, not NV21 VU.
struct Nv12ImageView
{
    unsigned width{};
    unsigned height{};
    ImagePlaneView y;
    ImagePlaneView uv;
};

struct ImageRegion
{
    unsigned x{};
    unsigned y{};
    unsigned width{};
    unsigned height{};
};

enum class YuvMatrix
{
    Bt601,
    Bt709
};
enum class YuvRange
{
    Full,
    Limited
};

// Interpretation is supplied explicitly; it is never inferred from resolution.
struct YuvInterpretation
{
    YuvMatrix matrix;
    YuvRange range;
};

struct RgbStatistics
{
    double red_mean{};
    double green_mean{};
    double blue_mean{};
    double clipped_component_fraction{};
};

struct ImageQualityStatistics
{
    std::uint64_t pixels{};
    double y_mean{};
    double y_stddev{};
    double cb_mean{};
    double cr_mean{};
    double y_code_le16_fraction{};
    double y_code_ge235_fraction{};
    // Mean squared right/down Y differences, not MTF or a calibrated focus score.
    double luma_gradient_energy{};
    std::optional<RgbStatistics> rgb;
};

struct ImageCodeError
{
    std::uint64_t samples{};
    double mean_error{}; // candidate minus reference, in 8-bit code values.
    double mean_absolute_error{};
    double mean_squared_error{};
    unsigned max_absolute_error{};
    double changed_fraction{};
    // Peak is always 255; identical inputs have no finite PSNR (null).
    std::optional<double> psnr_db;
};

struct Nv12Comparison
{
    ImageCodeError y;
    ImageCodeError cb;
    ImageCodeError cr;
};

struct NeutralPatchRatios
{
    double red_over_green{};
    double blue_over_green{};
    double channel_spread_over_mean{};
};

struct NeutralPatchStatistics
{
    std::uint64_t pixels{};
    std::uint64_t eligible_pixels{};
    std::uint64_t low_channel_pixels{};
    std::uint64_t high_channel_pixels{};
    double luma_stddev{};
    // Diagnostic sampling gate: >=256 samples, >=90% RGB channels in [24,247],
    // and Y stddev <=12. These are policy bounds, not a calibration standard.
    // Passing does not establish that the physical target is neutral.
    std::optional<NeutralPatchRatios> ratios;
};

// Caller explicitly identifies a supposed neutral patch and color interpretation.
// Ratios use interpreted nonlinear RGB codes; they are not ISP gains or DeltaE.
NeutralPatchStatistics measure_neutral_patch(const Nv12ImageView& image,
                                             ImageRegion region,
                                             YuvInterpretation interpretation);

// No alignment, resizing or color conversion. Caller verifies same content and
// interpretation. ROI must align to complete 2x2 chroma blocks.
Nv12Comparison
compare_nv12(const Nv12ImageView& reference, const Nv12ImageView& candidate, ImageRegion region);

void validate_nv12(const Nv12ImageView& image);
ImageQualityStatistics measure_nv12(const Nv12ImageView& image,
                                    ImageRegion region,
                                    std::optional<YuvInterpretation> interpretation = std::nullopt);
std::vector<std::uint8_t> render_nv12_rgb(const Nv12ImageView& image,
                                          YuvInterpretation interpretation);
} // namespace rkrobot
