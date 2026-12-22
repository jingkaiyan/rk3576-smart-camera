#include "object_detection.hpp"
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

int main(int argc, char** argv)
{
    if (argc < 4 || argc > 6)
    {
        std::cerr << "Usage: vision_infer model.rknn letterbox-model-size.rgb source-aspect "
                     "[core0|core1|dual] [--float-output]\n";
        return 2;
    }
    try
    {
        std::size_t consumed = 0;
        const float aspect = std::stof(argv[3], &consumed);
        if (argv[3][consumed] || !std::isfinite(aspect) || aspect <= 0)
        {
            throw std::invalid_argument("Invalid source aspect ratio");
        }
        const std::string core = argc >= 5 ? argv[4] : "dual";
        if (core != "core0" && core != "core1" && core != "dual")
        {
            throw std::invalid_argument("Expected core0, core1 or dual");
        }
        const auto selection = core == "dual"    ? rkrobot::DetectionCores::Dual
                               : core == "core1" ? rkrobot::DetectionCores::Core1
                                                 : rkrobot::DetectionCores::Core0;
        const bool float_output = argc == 6;
        if (float_output && std::string(argv[5]) != "--float-output")
        {
            throw std::invalid_argument("Expected --float-output");
        }
        rkrobot::ObjectDetector model(argv[1], selection, !float_output);
        const int side = model.input_size();
        std::vector<unsigned char> rgb(side * side * 3);
        std::ifstream input(argv[2], std::ios::binary);
        if (!input.read(reinterpret_cast<char*>(rgb.data()), rgb.size())
            || input.peek() != std::char_traits<char>::eof())
        {
            throw std::runtime_error("RGB input size does not match model");
        }

        std::vector<rkrobot::Detection> result;
        double total = 0;
        for (int i = 0; i < 6; ++i)
        {
            const auto start = std::chrono::steady_clock::now();
            result = model.infer(rgb.data(), rgb.size(), aspect);
            if (i > 0)
            {
                total += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()
                                                                   - start)
                             .count();
            }
        }
        std::cout << "{\"backend\":\"RKNN NPU\",\"model\":\"YOLO26\","
                  << "\"float_output\":" << (float_output ? "true" : "false")
                  << ",\"input_size\":" << side << ",\"cores\":\"" << core
                  << "\",\"warm_runs\":5,\"mean_ms\":" << total / 5 << ",\"boxes\":[";
        for (std::size_t i = 0; i < result.size(); ++i)
        {
            const auto& box = result[i];
            if (i)
            {
                std::cout << ',';
            }
            std::cout << "{\"class\":" << box.category << ",\"score\":" << box.score
                      << ",\"x\":" << box.x << ",\"y\":" << box.y << ",\"w\":" << box.width
                      << ",\"h\":" << box.height << '}';
        }
        std::cout << "]}\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
