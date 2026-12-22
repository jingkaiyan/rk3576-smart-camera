#include "av_sync_pairing.hpp"
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

int main(int argc, char** argv)
{
    try
    {
        if (argc != 2)
        {
            throw std::runtime_error("Usage: av_sync_pairing_probe reviewed-events.tsv");
        }
        std::ifstream file(argv[1]);
        if (!file)
        {
            throw std::runtime_error("Cannot open reviewed event intervals");
        }
        std::vector<rkrobot::AvEventPair> pairs;
        std::string line;
        while (std::getline(file, line))
        {
            if (line.find_first_not_of(" \t\r") == std::string::npos
                || line[line.find_first_not_of(" \t\r")] == '#')
            {
                continue;
            }
            rkrobot::AvEventPair pair;
            std::istringstream input(line);
            if (!(input >> pair.video.earliest_ns >> pair.video.latest_ns >> pair.audio.earliest_ns
                  >> pair.audio.latest_ns))
            {
                throw std::runtime_error("Expected four integer nanosecond timestamps per event");
            }
            input >> std::ws;
            if (!input.eof() || pairs.size() == 16)
            {
                throw std::runtime_error("Extra fields or more than sixteen reviewed event pairs");
            }
            pairs.push_back(pair);
        }
        const auto result = rkrobot::measure_av_event_pairs(pairs);
        std::cout
            << std::fixed << std::setprecision(6)
            << "{\"scope\":\"reviewed content in recorded media; not display/speaker latency\","
            << "\"sign\":\"positive means audio is late\",\"tolerance_ms\":50,"
            << "\"measured\":" << (result.measured ? "true" : "false")
            << ",\"passed\":" << (result.passed ? "true" : "false") << ",\"reason\":\""
            << result.reason << "\",\"maximum_error_ms\":";
        if (result.maximum_error_ms)
        {
            std::cout << *result.maximum_error_ms;
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"median_offset_ms\":";
        if (result.median_offset_ms)
        {
            std::cout << *result.median_offset_ms;
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"spread_ms\":";
        if (result.spread_ms)
        {
            std::cout << *result.spread_ms;
        }
        else
        {
            std::cout << "null";
        }
        std::cout << ",\"audio_minus_video_ms\":[";
        bool first = true;
        for (const auto& offset : result.audio_minus_video)
        {
            if (!first)
            {
                std::cout << ',';
            }
            std::cout << '[' << offset.earliest_ms << ',' << offset.latest_ms << ']';
            first = false;
        }
        std::cout << "]}\n";
        return result.measured ? (result.passed ? 0 : 1) : 2;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
