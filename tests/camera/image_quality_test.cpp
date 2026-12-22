#include "image_quality.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

void near(double actual, double expected, double tolerance = 1e-8)
{
    require(std::abs(actual - expected) <= tolerance, "Numeric quality contract mismatch");
}

template <class Function> void rejected(Function operation)
{
    try
    {
        operation();
    }
    catch (const std::invalid_argument&)
    {
        return;
    }
    throw std::runtime_error("Invalid image unexpectedly accepted");
}

void comparison_contract()
{
    std::array<std::uint8_t, 22> reference_y{};
    std::array<std::uint8_t, 10> reference_uv{};
    std::array<std::uint8_t, 28> candidate_y{};
    std::array<std::uint8_t, 12> candidate_uv{};
    reference_y.fill(10);
    reference_uv.fill(128);
    candidate_y.fill(255);
    candidate_uv.fill(255);
    for (unsigned row = 0; row < 4; ++row)
    {
        std::fill_n(candidate_y.data() + row * 8, 4, 14);
    }
    for (unsigned row = 0; row < 2; ++row)
    {
        for (unsigned x = 0; x < 4; x += 2)
        {
            candidate_uv[row * 8 + x] = 126;
            candidate_uv[row * 8 + x + 1] = 131;
        }
    }
    const rkrobot::Nv12ImageView reference{4,
                                           4,
                                           {reference_y.data(), reference_y.size(), 6},
                                           {reference_uv.data(), reference_uv.size(), 6}};
    auto candidate = rkrobot::Nv12ImageView{4,
                                            4,
                                            {candidate_y.data(), candidate_y.size(), 8},
                                            {candidate_uv.data(), candidate_uv.size(), 8}};
    auto errors = rkrobot::compare_nv12(reference, candidate, {0, 0, 4, 4});
    require(errors.y.samples == 16 && errors.cb.samples == 4 && errors.cr.samples == 4,
            "Unexpected plane sample counts");
    near(errors.y.mean_error, 4);
    near(errors.y.mean_absolute_error, 4);
    near(errors.y.mean_squared_error, 16);
    near(*errors.y.psnr_db, 10 * std::log10(255.0 * 255 / 16));
    near(errors.y.changed_fraction, 1);
    require(errors.y.max_absolute_error == 4, "Padding contributed to error");
    near(errors.cb.mean_error, -2);
    near(errors.cr.mean_error, 3);
    const auto identical = rkrobot::compare_nv12(reference, reference, {0, 0, 4, 4});
    near(identical.y.mean_squared_error, 0);
    require(!identical.y.psnr_db && identical.y.max_absolute_error == 0,
            "Identical frame PSNR must be represented without infinity");
    const auto roi = rkrobot::compare_nv12(reference, candidate, {2, 2, 2, 2});
    require(roi.y.samples == 4 && roi.cb.samples == 1, "ROI counted full image");
    candidate_y[0] = 0;
    errors = rkrobot::compare_nv12(reference, candidate, {0, 0, 4, 4});
    near(errors.y.mean_error, 3.125);
    near(errors.y.mean_absolute_error, 4.375);
    near(errors.y.mean_squared_error, 21.25);
    require(errors.y.max_absolute_error == 10, "Maximum code error mismatch");
    for (const auto region : {rkrobot::ImageRegion{1, 0, 2, 2},
                              rkrobot::ImageRegion{0, 0, 3, 2},
                              rkrobot::ImageRegion{~0U, 0, 2, 2}})
    {
        rejected(
            [&]
            {
                rkrobot::compare_nv12(reference, candidate, region);
            });
    }
    candidate.width = 2;
    rejected(
        [&]
        {
            rkrobot::compare_nv12(reference, candidate, {0, 0, 2, 2});
        });
    candidate = reference;
    candidate.uv.bytes = 1;
    rejected(
        [&]
        {
            rkrobot::compare_nv12(reference, candidate, {0, 0, 4, 4});
        });
}
} // namespace

void neutral_patch_contract()
{
    std::array<std::uint8_t, 1280> y;
    std::array<std::uint8_t, 640> uv;
    y.fill(255);
    uv.fill(255);
    for (unsigned row = 0; row < 32; ++row)
    {
        std::fill_n(y.data() + row * 40, 32, 128);
    }
    for (unsigned row = 0; row < 16; ++row)
    {
        std::fill_n(uv.data() + row * 40, 32, 128);
    }
    const rkrobot::Nv12ImageView image{
        32, 32, {y.data(), y.size(), 40}, {uv.data(), uv.size(), 40}};
    const rkrobot::ImageRegion region{0, 0, 32, 32};
    const rkrobot::YuvInterpretation full{rkrobot::YuvMatrix::Bt709, rkrobot::YuvRange::Full};
    const auto neutral = rkrobot::measure_neutral_patch(image, region, full);
    require(neutral.eligible_pixels == 1024 && neutral.ratios.has_value(),
            "Padded gray ROI rejected");
    near(neutral.ratios->red_over_green, 1);
    near(neutral.ratios->blue_over_green, 1);
    near(neutral.ratios->channel_spread_over_mean, 0);
    for (unsigned row = 0; row < 16; ++row)
    {
        for (unsigned x = 0; x < 32; x += 2)
        {
            uv[row * 40 + x] = 116;
            uv[row * 40 + x + 1] = 132;
        }
    }
    const auto cast = rkrobot::measure_neutral_patch(image, region, full);
    require(cast.ratios && cast.ratios->blue_over_green < 0.9, "Blue deficit was not measured");
    const auto sd = rkrobot::measure_neutral_patch(
        image, region, {rkrobot::YuvMatrix::Bt601, rkrobot::YuvRange::Full});
    require(sd.ratios && std::abs(sd.ratios->blue_over_green - cast.ratios->blue_over_green) > .001,
            "Explicit matrix must affect patch interpretation");
    uv.fill(128);
    for (const unsigned level : {0U, 255U})
    {
        y.fill(level);
        const auto invalid = rkrobot::measure_neutral_patch(image, region, full);
        require(!invalid.ratios && invalid.eligible_pixels == 0, "Clipped/dark patch accepted");
    }
    for (unsigned row = 0; row < 32; ++row)
    {
        std::fill_n(y.data() + row * 40, 32, row % 2 ? 100 : 156);
    }
    require(!rkrobot::measure_neutral_patch(image, region, full).ratios, "Textured patch accepted");
    y.fill(128);
    require(!rkrobot::measure_neutral_patch(image, {0, 0, 8, 8}, full).ratios,
            "Too few samples accepted");
    rejected(
        [&]
        {
            rkrobot::measure_neutral_patch(image, {32, 0, 2, 2}, full);
        });
    rejected(
        [&]
        {
            rkrobot::measure_neutral_patch(
                image, region, {static_cast<rkrobot::YuvMatrix>(99), full.range});
        });
}

int main()
{
    try
    {
        comparison_contract();
        neutral_patch_contract();
        // Deliberately bright padding must not affect the image statistics.
        std::array<std::uint8_t, 22> y;
        std::array<std::uint8_t, 10> uv;
        y.fill(255);
        uv.fill(255);
        for (unsigned row = 0; row < 4; ++row)
        {
            std::fill_n(y.data() + row * 6, 4, 128);
        }
        for (unsigned row = 0; row < 2; ++row)
        {
            std::fill_n(uv.data() + row * 6, 4, 128);
        }
        rkrobot::Nv12ImageView image{4, 4, {y.data(), y.size(), 6}, {uv.data(), uv.size(), 6}};
        const auto plain = rkrobot::measure_nv12(image, {0, 0, 4, 4});
        require(plain.pixels == 16 && !plain.rgb, "Unexpected implicit RGB interpretation");
        near(plain.y_mean, 128);
        near(plain.y_stddev, 0);
        near(plain.cb_mean, 128);
        near(plain.cr_mean, 128);
        near(plain.luma_gradient_energy, 0);
        near(plain.y_code_le16_fraction, 0);
        near(plain.y_code_ge235_fraction, 0);

        const rkrobot::YuvInterpretation limited{rkrobot::YuvMatrix::Bt601,
                                                 rkrobot::YuvRange::Limited};
        const rkrobot::YuvInterpretation full{rkrobot::YuvMatrix::Bt601, rkrobot::YuvRange::Full};
        for (unsigned row = 0; row < 4; ++row)
        {
            std::fill_n(y.data() + row * 6, 4, 16);
        }
        auto stats = rkrobot::measure_nv12(image, {0, 0, 4, 4}, limited);
        near(stats.rgb->red_mean, 0);
        near(stats.rgb->green_mean, 0);
        near(stats.rgb->blue_mean, 0);
        near(stats.y_code_le16_fraction, 1);
        near(rkrobot::measure_nv12(image, {0, 0, 4, 4}, full).rgb->green_mean, 16);
        for (unsigned row = 0; row < 4; ++row)
        {
            std::fill_n(y.data() + row * 6, 4, 235);
        }
        stats = rkrobot::measure_nv12(image, {0, 0, 4, 4}, limited);
        near(stats.rgb->red_mean, 255);
        near(stats.rgb->green_mean, 255);
        near(stats.rgb->blue_mean, 255);
        near(stats.y_code_ge235_fraction, 1);

        // Independent conventional BT.601 limited-range red test vector.
        for (unsigned row = 0; row < 4; ++row)
        {
            std::fill_n(y.data() + row * 6, 4, 81);
        }
        for (unsigned row = 0; row < 2; ++row)
        {
            for (unsigned column = 0; column < 4; column += 2)
            {
                uv[row * 6 + column] = 90;
                uv[row * 6 + column + 1] = 240;
            }
        }
        stats = rkrobot::measure_nv12(image, {1, 1, 2, 2}, limited);
        near(stats.rgb->red_mean, 254.43993, .001);
        near(stats.rgb->green_mean, 0, 1);
        near(stats.rgb->blue_mean, 0, 1);
        const auto rendered = rkrobot::render_nv12_rgb(image, limited);
        require(rendered.size() == 48 && rendered[0] == 254 && rendered[1] <= 1 && rendered[2] <= 1,
                "NV12 red vector was interpreted as VU or wrong range");

        // A plane with multiple chroma blocks checks odd-origin ROI addressing.
        uv[0] = 100;
        uv[1] = 110;
        uv[2] = 120;
        uv[3] = 130;
        uv[6] = 140;
        uv[7] = 150;
        uv[8] = 160;
        uv[9] = 170;
        stats = rkrobot::measure_nv12(image, {1, 1, 2, 2});
        near(stats.cb_mean, 130);
        near(stats.cr_mean, 140);
        for (unsigned row = 0; row < 4; ++row)
        {
            for (unsigned column = 0; column < 4; ++column)
            {
                y[row * 6 + column] = column * 10;
            }
        }
        near(rkrobot::measure_nv12(image, {0, 0, 4, 4}).luma_gradient_energy, 100);

        auto bad = image;
        bad.y.bytes = 21;
        rejected(
            [&]
            {
                rkrobot::validate_nv12(bad);
            });
        bad = image;
        bad.uv.bytes = 9;
        rejected(
            [&]
            {
                rkrobot::validate_nv12(bad);
            });
        bad = image;
        bad.y.stride = 3;
        rejected(
            [&]
            {
                rkrobot::validate_nv12(bad);
            });
        bad = image;
        bad.uv.data = nullptr;
        rejected(
            [&]
            {
                rkrobot::validate_nv12(bad);
            });
        bad = image;
        bad.width = 3;
        rejected(
            [&]
            {
                rkrobot::validate_nv12(bad);
            });
        bad = image;
        bad.height = 0;
        rejected(
            [&]
            {
                rkrobot::validate_nv12(bad);
            });
        rejected(
            [&]
            {
                rkrobot::measure_nv12(image, {3, 0, 2, 2});
            });
        rejected(
            [&]
            {
                rkrobot::measure_nv12(image, {0, 0, 1, 2});
            });
        rejected(
            [&]
            {
                rkrobot::measure_nv12(image, {~0U, 0, 2, 2});
            });
        rejected(
            [&]
            {
                rkrobot::render_nv12_rgb(image, {static_cast<rkrobot::YuvMatrix>(99), full.range});
            });
        rejected(
            [&]
            {
                rkrobot::render_nv12_rgb(image, {full.matrix, static_cast<rkrobot::YuvRange>(99)});
            });
        const auto hd = rkrobot::render_nv12_rgb(image, {rkrobot::YuvMatrix::Bt709, full.range});
        require(hd != rkrobot::render_nv12_rgb(image, full), "Matrix selection did not change RGB");
        std::cout << "image quality stride, ROI, range/matrix and rejection contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
