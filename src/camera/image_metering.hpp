#pragma once
#include "image_quality.hpp"
#include <array>

namespace rkrobot
{
// Post-ISP 8-bit Y codes: not RAW AE statistics, linear light, lux or SNR.
struct LumaDistribution
{
    std::array<std::uint64_t, 256> histogram{};
    std::uint64_t pixels{};
    double mean{};
    unsigned p10{}, median{}, p90{}; // Nearest-rank percentiles.
    double code_le16_fraction{}, code_ge235_fraction{};
};

struct LumaTile
{
    ImageRegion region;
    LumaDistribution distribution;
};

LumaDistribution measure_luma(const Nv12ImageView& image, ImageRegion region);
// Row-major, non-overlapping tiles cover the ROI exactly, with 2x2 alignment.
// This display grid does not establish correspondence with the RAW AE grid.
std::vector<LumaTile> measure_luma_grid(const Nv12ImageView& image,
                                        ImageRegion region,
                                        unsigned columns = 15,
                                        unsigned rows = 15);
} // namespace rkrobot
