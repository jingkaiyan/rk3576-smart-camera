#include "image_metering.hpp"
#include "nv12_file_layout.hpp"
#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>

namespace
{
rkrobot::ImageRegion parse_roi(const std::string& text)
{
    std::istringstream input(text);
    std::array<unsigned, 4> numbers{};
    for (auto& number : numbers)
    {
        std::string part;
        if (!std::getline(input, part, ',') || part.empty()
            || part.find_first_not_of("0123456789") != std::string::npos)
        {
            throw std::invalid_argument("ROI requires x,y,width,height");
        }
        const auto value = std::stoull(part);
        if (value > 8192)
        {
            throw std::invalid_argument("ROI coordinate exceeds bound");
        }
        number = static_cast<unsigned>(value);
    }
    if (!input.eof())
    {
        throw std::invalid_argument("Unexpected ROI suffix");
    }
    return {numbers[0], numbers[1], numbers[2], numbers[3]};
}

void distribution(const rkrobot::LumaDistribution& value)
{
    std::cout << "{\"pixels\":" << value.pixels << ",\"mean\":" << value.mean
              << ",\"p10\":" << value.p10 << ",\"median\":" << value.median
              << ",\"p90\":" << value.p90 << ",\"code_le16_fraction\":" << value.code_le16_fraction
              << ",\"code_ge235_fraction\":" << value.code_ge235_fraction << '}';
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--help")
    {
        std::cout << "isp_metering_probe --input FRAME --layout LAYOUT [--roi x,y,width,height]\n"
                     "Read-only post-ISP NV12 Y histogram and 15x15 grid; not RAW AE or lux.\n";
        return 0;
    }
    try
    {
        std::map<std::string, std::string> options;
        for (int index = 1; index < argc; index += 2)
        {
            const std::string key = argv[index];
            if (index + 1 >= argc || (key != "--input" && key != "--layout" && key != "--roi")
                || !options.emplace(key, argv[index + 1]).second)
            {
                throw std::invalid_argument("Missing, duplicate or unknown option");
            }
        }
        if (!options.count("--input") || !options.count("--layout"))
        {
            throw std::invalid_argument("Both input frame and layout are required");
        }
        std::ifstream layout_file(options.at("--layout"));
        const auto layout = rkrobot::read_nv12_file_layout(layout_file);
        if (std::filesystem::file_size(options.at("--input")) != layout.file_bytes)
        {
            throw std::invalid_argument("Frame size differs from validated layout");
        }
        std::vector<std::uint8_t> bytes(layout.file_bytes);
        std::ifstream frame(options.at("--input"), std::ios::binary);
        if (!frame.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
        {
            throw std::runtime_error("Cannot read complete frame");
        }
        const rkrobot::Nv12ImageView image{
            layout.width,
            layout.height,
            {bytes.data(), layout.uv_offset, layout.y_stride},
            {bytes.data() + layout.uv_offset, bytes.size() - layout.uv_offset, layout.uv_stride}};
        const auto region = options.count("--roi")
                                ? parse_roi(options.at("--roi"))
                                : rkrobot::ImageRegion{0, 0, layout.width, layout.height};
        const auto overall = rkrobot::measure_luma(image, region);
        const auto tiles = rkrobot::measure_luma_grid(image, region);
        std::cout << std::setprecision(12)
                  << "{\"scope\":\"post-ISP 8-bit Y codes; not RAW AE, lux, SNR or an exposure "
                     "recommendation\","
                     "\"explicit_roi\":"
                  << (options.count("--roi") ? "true" : "false") << ",\"region\":[" << region.x
                  << ',' << region.y << ',' << region.width << ',' << region.height
                  << "],\"summary\":";
        distribution(overall);
        std::cout << ",\"histogram\":[";
        for (unsigned i = 0; i < overall.histogram.size(); ++i)
        {
            std::cout << (i ? "," : "") << overall.histogram[i];
        }
        std::cout << "],\"grid\":{\"columns\":15,\"rows\":15,\"order\":\"row-major\",\"tiles\":[";
        for (std::size_t i = 0; i < tiles.size(); ++i)
        {
            const auto& tile = tiles[i];
            std::cout << (i ? "," : "") << "{\"region\":[" << tile.region.x << ',' << tile.region.y
                      << ',' << tile.region.width << ',' << tile.region.height << "],\"summary\":";
            distribution(tile.distribution);
            std::cout << '}';
        }
        std::cout << "]}}\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
