#include "image_metering.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
void require(bool condition, const char* reason)
{
    if (!condition)
    {
        throw std::runtime_error(reason);
    }
}

template <class Function> void rejected(Function action)
{
    try
    {
        action();
    }
    catch (const std::invalid_argument&)
    {
        return;
    }
    throw std::runtime_error("Invalid input accepted");
}
} // namespace

int main()
{
    try
    {
        // Padding bytes are deliberately bright and must not enter statistics.
        std::vector<std::uint8_t> y(6 * 4, 255), uv(6 * 2, 128);
        for (unsigned row = 0; row < 4; ++row)
        {
            for (unsigned col = 0; col < 4; ++col)
            {
                y[row * 6 + col] = row < 2 ? (col < 2 ? 0 : 16) : (col < 2 ? 235 : 255);
            }
        }
        rkrobot::Nv12ImageView image{4, 4, {y.data(), y.size(), 6}, {uv.data(), uv.size(), 6}};
        auto stats = rkrobot::measure_luma(image, {0, 0, 4, 4});
        require(stats.pixels == 16 && stats.mean == 126.5, "Histogram mean or padding error");
        require(stats.p10 == 0 && stats.median == 16 && stats.p90 == 255, "Percentile rank error");
        require(stats.code_le16_fraction == .5 && stats.code_ge235_fraction == .5,
                "Threshold boundary error");
        require(stats.histogram[0] == 4 && stats.histogram[16] == 4 && stats.histogram[235] == 4
                    && stats.histogram[255] == 4,
                "Histogram code counts differ");
        auto tiles = rkrobot::measure_luma_grid(image, {0, 0, 4, 4}, 2, 2);
        const unsigned expected[] = {0, 16, 235, 255};
        for (unsigned i = 0; i < 4; ++i)
        {
            require(tiles[i].distribution.pixels == 4 && tiles[i].distribution.mean == expected[i],
                    "Row-major tile assignment error");
        }
        const auto roi = rkrobot::measure_luma(image, {2, 2, 2, 2});
        require(roi.mean == 255 && roi.p10 == 255 && roi.median == 255, "ROI offset error");
        rejected(
            [&]
            {
                rkrobot::measure_luma(image, {1, 0, 2, 2});
            });
        rejected(
            [&]
            {
                rkrobot::measure_luma(image, {0, 0, 0, 2});
            });
        rejected(
            [&]
            {
                rkrobot::measure_luma(image, {std::numeric_limits<unsigned>::max() - 1, 0, 4, 2});
            });
        rejected(
            [&]
            {
                rkrobot::measure_luma_grid(image, {0, 0, 4, 4}, 3, 2);
            });
        rejected(
            [&]
            {
                rkrobot::measure_luma_grid(image, {0, 0, 4, 4}, 0, 2);
            });
        auto invalid = image;
        invalid.y.bytes = 4;
        rejected(
            [&]
            {
                rkrobot::measure_luma(invalid, {0, 0, 4, 4});
            });

        // Non-divisible dimensions and a nonzero ROI origin: no gaps/overlaps.
        y.assign(34 * 20, 90);
        uv.assign(34 * 10, 128);
        image = {34, 20, {y.data(), y.size(), 34}, {uv.data(), uv.size(), 34}};
        tiles = rkrobot::measure_luma_grid(image, {2, 2, 30, 16}, 7, 3);
        std::vector<unsigned> coverage(34 * 20, 0);
        for (const auto& tile : tiles)
        {
            for (unsigned row = tile.region.y; row < tile.region.y + tile.region.height; ++row)
            {
                for (unsigned col = tile.region.x; col < tile.region.x + tile.region.width; ++col)
                {
                    ++coverage[row * 34 + col];
                }
            }
        }
        require(std::count(coverage.begin(), coverage.end(), 1) == 30 * 16
                    && *std::max_element(coverage.begin(), coverage.end()) == 1,
                "Grid coverage must be exact");
        std::cout
            << "Luma codes, padded stride, percentiles, ROI, bounds and grid coverage passed\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
