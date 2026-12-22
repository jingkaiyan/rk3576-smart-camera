#include "image_quality.hpp"
#include "nv12_file_layout.hpp"
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace
{
struct Options
{
    std::string input;
    std::string ppm;
    std::string compare;
    std::string layout_path;
    std::optional<rkrobot::Nv12FileLayout> layout;
    bool manual_layout{};
    unsigned width{}, height{};
    std::size_t y_stride{}, uv_stride{}, uv_offset{};
    std::optional<rkrobot::ImageRegion> region;
    std::optional<rkrobot::YuvMatrix> matrix;
    std::optional<rkrobot::YuvRange> range;
    bool neutral_reference{};
};

std::size_t number(const std::string& text)
{
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos)
    {
        throw std::invalid_argument("Expected an unsigned decimal integer");
    }
    const auto value = std::stoull(text);
    if (value > 128 * 1024 * 1024)
    {
        throw std::invalid_argument("Numeric argument exceeds diagnostic bound");
    }
    return static_cast<std::size_t>(value);
}

rkrobot::ImageRegion region(const std::string& text)
{
    std::istringstream input(text);
    std::string part;
    std::array<unsigned, 4> values{};
    for (auto& value : values)
    {
        if (!std::getline(input, part, ','))
        {
            throw std::invalid_argument("ROI requires x,y,width,height");
        }
        value = static_cast<unsigned>(number(part));
    }
    if (!input.eof())
    {
        throw std::invalid_argument("Unexpected data after ROI");
    }
    return {values[0], values[1], values[2], values[3]};
}

Options parse(int argc, char** argv)
{
    Options result;
    for (int index = 1; index < argc; ++index)
    {
        const std::string key = argv[index];
        if (++index >= argc)
        {
            throw std::invalid_argument("Missing value for " + key);
        }
        const std::string value = argv[index];
        if (key == "--width" || key == "--height" || key == "--y-stride" || key == "--uv-stride"
            || key == "--uv-offset")
        {
            result.manual_layout = true;
        }
        if (key == "--reference")
        {
            if (value != "neutral" || result.neutral_reference)
            {
                throw std::invalid_argument("Reference must be a single explicit neutral option");
            }
            result.neutral_reference = true;
        }
        else if (key == "--input")
        {
            result.input = value;
        }
        else if (key == "--ppm")
        {
            result.ppm = value;
        }
        else if (key == "--compare")
        {
            if (!result.compare.empty())
            {
                throw std::invalid_argument("Duplicate comparison option");
            }
            result.compare = value;
        }
        else if (key == "--layout")
        {
            if (!result.layout_path.empty())
            {
                throw std::invalid_argument("Duplicate layout option");
            }
            result.layout_path = value;
        }
        else if (key == "--width")
        {
            result.width = static_cast<unsigned>(number(value));
        }
        else if (key == "--height")
        {
            result.height = static_cast<unsigned>(number(value));
        }
        else if (key == "--y-stride")
        {
            result.y_stride = number(value);
        }
        else if (key == "--uv-stride")
        {
            result.uv_stride = number(value);
        }
        else if (key == "--uv-offset")
        {
            result.uv_offset = number(value);
        }
        else if (key == "--roi")
        {
            result.region = region(value);
        }
        else if (key == "--matrix")
        {
            if (value == "bt601")
            {
                result.matrix = rkrobot::YuvMatrix::Bt601;
            }
            else if (value == "bt709")
            {
                result.matrix = rkrobot::YuvMatrix::Bt709;
            }
            else
            {
                throw std::invalid_argument("Matrix must be bt601 or bt709");
            }
        }
        else if (key == "--range")
        {
            if (value == "full")
            {
                result.range = rkrobot::YuvRange::Full;
            }
            else if (value == "limited")
            {
                result.range = rkrobot::YuvRange::Limited;
            }
            else
            {
                throw std::invalid_argument("Range must be full or limited");
            }
        }
        else
        {
            throw std::invalid_argument("Unknown option: " + key);
        }
    }
    if (!result.layout_path.empty())
    {
        if (result.manual_layout)
        {
            throw std::invalid_argument(
                "Saved layout cannot be mixed with manual dimensions/strides");
        }
        std::ifstream input(result.layout_path);
        result.layout = rkrobot::read_nv12_file_layout(input);
        result.width = result.layout->width;
        result.height = result.layout->height;
        result.y_stride = result.layout->y_stride;
        result.uv_stride = result.layout->uv_stride;
        result.uv_offset = result.layout->uv_offset;
    }
    if (result.input.empty() || result.width < 2 || result.height < 2 || result.width > 8192
        || result.height > 8192 || bool(result.matrix) != bool(result.range)
        || (!result.ppm.empty() && !result.matrix)
        || (result.neutral_reference && (!result.region || !result.matrix)))
    {
        throw std::invalid_argument(
            "Input/dimensions required; RGB needs matrix AND range; neutral reference needs ROI");
    }
    if (!result.y_stride)
    {
        result.y_stride = result.width;
    }
    if (!result.uv_stride)
    {
        result.uv_stride = result.y_stride;
    }
    if (!result.uv_offset)
    {
        result.uv_offset = result.y_stride * result.height;
    }
    return result;
}

std::vector<std::uint8_t> read_frame(const std::string& path)
{
    const auto size = std::filesystem::file_size(path);
    if (!size || size > 128 * 1024 * 1024)
    {
        throw std::invalid_argument("Input must be one NV12 frame, at most 128 MiB");
    }
    std::ifstream input(path, std::ios::binary);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    input.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
    if (!input || input.gcount() != static_cast<std::streamsize>(bytes.size()))
    {
        throw std::runtime_error("Cannot read complete input frame");
    }
    return bytes;
}

rkrobot::Nv12ImageView view(const std::vector<std::uint8_t>& bytes, const Options& options)
{
    if (options.layout && bytes.size() != options.layout->file_bytes)
    {
        throw std::invalid_argument("File size differs from saved single-frame layout");
    }
    if (options.y_stride > 65536 || options.uv_stride > 65536
        || options.uv_offset < (options.height - 1) * options.y_stride + options.width
        || options.uv_offset >= bytes.size()
        || bytes.size() > options.uv_offset + options.uv_stride * (options.height / 2))
    {
        throw std::invalid_argument("Invalid UV offset or overlapping NV12 planes");
    }
    rkrobot::Nv12ImageView image{
        options.width,
        options.height,
        {bytes.data(), options.uv_offset, options.y_stride},
        {bytes.data() + options.uv_offset, bytes.size() - options.uv_offset, options.uv_stride}};
    rkrobot::validate_nv12(image);
    return image;
}

void print_error(const rkrobot::ImageCodeError& error)
{
    std::cout << "{\"samples\":" << error.samples << ",\"mean_error\":" << error.mean_error
              << ",\"mae\":" << error.mean_absolute_error << ",\"mse\":" << error.mean_squared_error
              << ",\"max_absolute_error\":" << error.max_absolute_error
              << ",\"changed_fraction\":" << error.changed_fraction
              << ",\"identical\":" << (error.max_absolute_error == 0 ? "true" : "false")
              << ",\"psnr_db\":";
    if (error.psnr_db)
    {
        std::cout << *error.psnr_db;
    }
    else
    {
        std::cout << "null";
    }
    std::cout << '}';
}

struct FileCloser
{
    void operator()(std::FILE* file) const noexcept
    {
        std::fclose(file);
    }
};

void save_ppm(const std::string& path,
              const rkrobot::Nv12ImageView& image,
              rkrobot::YuvInterpretation interpretation)
{
    const auto bytes = rkrobot::render_nv12_rgb(image, interpretation);
    std::unique_ptr<std::FILE, FileCloser> output(std::fopen(path.c_str(), "wbx"));
    if (!output)
    {
        throw std::runtime_error("Cannot create PPM; output must not already exist");
    }
    if (std::fprintf(output.get(), "P6\n%u %u\n255\n", image.width, image.height) < 0
        || std::fwrite(bytes.data(), 1, bytes.size(), output.get()) != bytes.size()
        || std::fflush(output.get()) != 0)
    {
        throw std::runtime_error("Incomplete PPM write");
    }
}

void print_neutral_patch(const rkrobot::NeutralPatchStatistics& patch)
{
    std::cout << "{\"neutrality_verified\":false,\"scope\":\"nonlinear RGB code ratios; "
                 "not ISP gains\","
              << "\"pixels\":" << patch.pixels << ",\"eligible_pixels\":" << patch.eligible_pixels
              << ",\"low_channel_pixels\":" << patch.low_channel_pixels
              << ",\"high_channel_pixels\":" << patch.high_channel_pixels
              << ",\"luma_stddev\":" << patch.luma_stddev
              << ",\"sample_gate_passed\":" << (patch.ratios ? "true" : "false") << ",\"ratios\":";
    if (patch.ratios)
    {
        std::cout << "{\"red_over_green\":" << patch.ratios->red_over_green
                  << ",\"blue_over_green\":" << patch.ratios->blue_over_green
                  << ",\"channel_spread_over_mean\":" << patch.ratios->channel_spread_over_mean
                  << '}';
    }
    else
    {
        std::cout << "null";
    }
    std::cout << '}';
}

void print_statistics(const rkrobot::ImageQualityStatistics& value)
{
    std::cout << "{\"pixels\":" << value.pixels << ",\"y_mean\":" << value.y_mean
              << ",\"y_stddev\":" << value.y_stddev << ",\"cb_mean\":" << value.cb_mean
              << ",\"cr_mean\":" << value.cr_mean
              << ",\"y_code_le16_fraction\":" << value.y_code_le16_fraction
              << ",\"y_code_ge235_fraction\":" << value.y_code_ge235_fraction
              << ",\"luma_gradient_energy\":" << value.luma_gradient_energy << ",\"rgb\":";
    if (value.rgb)
    {
        std::cout << "{\"red_mean\":" << value.rgb->red_mean
                  << ",\"green_mean\":" << value.rgb->green_mean
                  << ",\"blue_mean\":" << value.rgb->blue_mean
                  << ",\"clipped_component_fraction\":" << value.rgb->clipped_component_fraction
                  << '}';
    }
    else
    {
        std::cout << "null";
    }
    std::cout << '}';
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--help")
    {
        std::cout
            << "isp_frame_probe --input FRAME.nv12 --width W --height H\n"
               " OR --input FRAME.nv12 --layout SAVED.layout\n"
               " [--y-stride N --uv-stride N --uv-offset N] [--roi x,y,w,h]\n"
               " [--matrix bt601|bt709 --range full|limited] [--ppm NEW.ppm]\n"
               " [--compare CANDIDATE.nv12] uses the SAME layout for both files.\n"
               " Comparison ROI must be even aligned; no alignment/resizing is performed.\n"
               " [--reference neutral] requires explicit ROI, matrix AND range.\n"
               "Offline analysis; reference neutrality is asserted by caller, not verified.\n";
        return 0;
    }
    try
    {
        const auto options = parse(argc, argv);
        const auto bytes = read_frame(options.input);
        const auto image = view(bytes, options);
        std::optional<rkrobot::Nv12Comparison> comparison;
        if (!options.compare.empty())
        {
            const auto candidate = read_frame(options.compare);
            comparison = rkrobot::compare_nv12(
                image,
                view(candidate, options),
                options.region.value_or(rkrobot::ImageRegion{0, 0, image.width, image.height}));
        }
        std::optional<rkrobot::YuvInterpretation> interpretation;
        if (options.matrix)
        {
            interpretation = {*options.matrix, *options.range};
        }
        const auto whole =
            rkrobot::measure_nv12(image, {0, 0, image.width, image.height}, interpretation);
        const auto roi = options.region
                             ? std::optional<rkrobot::ImageQualityStatistics>(
                                   rkrobot::measure_nv12(image, *options.region, interpretation))
                             : std::nullopt;
        if (!options.ppm.empty())
        {
            save_ppm(options.ppm, image, *interpretation);
        }
        std::cout << std::setprecision(10)
                  << "{\"scope\":\"offline ISP NV12 codes; not calibrated optical quality\","
                  << "\"width\":" << image.width << ",\"height\":" << image.height
                  << ",\"y_stride\":" << options.y_stride << ",\"uv_stride\":" << options.uv_stride
                  << ",\"uv_offset\":" << options.uv_offset << ",\"input_bytes\":" << bytes.size()
                  << ",\"layout_source\":\"" << (options.layout ? "saved" : "manual") << '"'
                  << ",\"layout_frame_binding_verified\":false,\"v4l2_metadata\":";
        if (options.layout)
        {
            const auto& layout = *options.layout;
            std::cout << "{\"fourcc\":" << layout.fourcc << ",\"planes\":" << layout.planes
                      << ",\"colorspace\":" << layout.colorspace
                      << ",\"transfer\":" << layout.transfer << ",\"encoding\":" << layout.encoding
                      << ",\"quantization\":" << layout.quantization << '}';
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"matrix\":";
        if (options.matrix)
        {
            std::cout << '"' << (*options.matrix == rkrobot::YuvMatrix::Bt601 ? "bt601" : "bt709")
                      << '"';
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"range\":";
        if (options.range)
        {
            std::cout << '"' << (*options.range == rkrobot::YuvRange::Full ? "full" : "limited")
                      << '"';
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"whole\":";
        print_statistics(whole);
        std::cout << ",\"roi\":";
        if (roi)
        {
            const auto region = *options.region;
            std::cout << "{\"rect\":[" << region.x << ',' << region.y << ',' << region.width << ','
                      << region.height << "],\"statistics\":";
            print_statistics(*roi);
            std::cout << '}';
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"neutral_reference\":";
        if (options.neutral_reference)
        {
            const auto patch = rkrobot::measure_neutral_patch(
                image, *options.region, {*options.matrix, *options.range});
            print_neutral_patch(patch);
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"comparison\":";
        if (comparison)
        {
            std::cout << "{\"scope\":\"aligned 8-bit code differences; peak=255\","
                         "\"content_alignment_verified\":false,\"y\":";
            print_error(comparison->y);
            std::cout << ",\"cb\":";
            print_error(comparison->cb);
            std::cout << ",\"cr\":";
            print_error(comparison->cr);
            std::cout << '}';
        }
        else
        {
            std::cout << "null";
        }
        std::cout << "}\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "isp_frame_probe: " << error.what() << '\n';
        return 1;
    }
}
