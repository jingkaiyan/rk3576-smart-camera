#include "rga_preprocessor.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
void require(bool condition, const char* reason)
{
    if (!condition)
    {
        throw std::runtime_error(reason);
    }
}

int byte(double value)
{
    return std::clamp(static_cast<int>(std::round(value)), 0, 255);
}
} // namespace

int main()
{
    try
    {
        constexpr int width = 1280, height = 720, y_pitch = 1312, uv_pitch = 1328;
        std::vector<unsigned char> y(y_pitch * height), uv(uv_pitch * height / 2);
        constexpr int colors[4][3] = {
            {16, 128, 128}, {81, 90, 240}, {145, 54, 34}, {235, 128, 128}};
        for (int row = 0; row < height; ++row)
        {
            for (int col = 0; col < width; ++col)
            {
                y[row * y_pitch + col] = colors[col / 320][0];
            }
        }
        for (int row = 0; row < height / 2; ++row)
        {
            for (int col = 0; col < width; col += 2)
            {
                uv[row * uv_pitch + col] = colors[col / 320][1];
                uv[row * uv_pitch + col + 1] = colors[col / 320][2];
            }
        }
        rkrobot::RgaPreprocessor preprocessor;
        rkrobot::Nv12FrameView view{
            y.data(), uv.data(), width, height, y_pitch, uv_pitch, true, false};
        double total = 0;
        for (int iteration = 0; iteration < 24; ++iteration)
        {
            view.full_range = iteration >= 12;
            const auto start = std::chrono::steady_clock::now();
            const auto* rgb = preprocessor.convert(view);
            if (iteration % 12 >= 2)
            {
                total += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()
                                                                   - start)
                             .count();
            }
            for (int i = 0; i < 4; ++i)
            {
                const bool full = view.full_range;
                const double c = colors[i][0] - (full ? 0 : 16), u = colors[i][1] - 128,
                             v = colors[i][2] - 128;
                const int reference[3] = {
                    byte((full ? 1 : 1.164) * c + (full ? 1.5748 : 1.793) * v),
                    byte((full ? 1 : 1.164) * c - (full ? .1873 : .213) * u
                         - (full ? .4681 : .533) * v),
                    byte((full ? 1 : 1.164) * c + (full ? 1.8556 : 2.112) * u)};
                const auto* pixel = rgb + (320 * 640 + 80 + i * 160) * 3;
                for (int channel = 0; channel < 3; ++channel)
                {
                    if (std::abs(int(pixel[channel]) - reference[channel]) > 4)
                    {
                        std::cerr << "bar=" << i << " channel=" << channel
                                  << " value=" << int(pixel[channel])
                                  << " expected=" << reference[channel] << '\n';
                        throw std::runtime_error("RGA BT709 color mismatch");
                    }
                }
            }
            require(rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0, "top letterbox not black");
            require(rgb[(639 * 640 + 320) * 3] == 0, "bottom letterbox not black");
        }
        rkrobot::RgaPreprocessor small(512);
        view.full_range = false;
        const auto* small_rgb = small.convert(view);
        require(small_rgb[0] == 0 && small_rgb[(256 * 512 + 448) * 3] >= 251,
                "512 RGA geometry failed");
        // Alternate slots and content. A stale import or alias would give the previous colour.
        rkrobot::RgaPreprocessor first(384), second(384);
        std::fill(uv.begin(), uv.end(), 128);
        view.full_range = true;
        const int center = (192 * 384 + 192) * 3;
        for (int i = 0; i < 12; ++i)
        {
            view.width = i % 2 ? 1280 : 640;
            view.height = i % 2 ? 720 : 360;
            const int grey = i % 3 ? 36 : 216;
            std::fill(y.begin(), y.end(), grey);
            const auto* a = first.convert(view);
            std::fill(y.begin(), y.end(), 255 - grey);
            const auto* b = second.convert(view);
            require(a != b && std::abs(a[center] - grey) < 6
                        && std::abs(b[center] - (255 - grey)) < 6,
                    "384 slot aliasing, stale mapping or wrong range");
            require(a[83 * 384 * 3] == 0 && b[300 * 384 * 3] == 0,
                    "384 padding must cover 84 rows on each side");
        }
        std::cout << "RGA NV12 separate/padded planes, BT709 limited/full color and black "
                     "letterbox passed; "
                  << "mean_preprocess_ms=" << total / 20 << '\n';
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
