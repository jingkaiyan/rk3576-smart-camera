#include "media_pull_graph.hpp"
#include "media_stream.hpp"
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
} // namespace

int main()
{
    try
    {
        rkrobot::StreamOptions options;
        const auto original =
            rkrobot::build_pull_graph(options, rkrobot::StreamProtocol::Srt, true);
        require(original.find("ignore-pcr") == std::string::npos,
                "default policy silently changed");
        const auto pts = rkrobot::build_pull_graph(
            options, rkrobot::StreamProtocol::Srt, true, rkrobot::SrtTiming::PreservePts);
        require(pts.find("tsdemux name=demux ignore-pcr=true") != std::string::npos,
                "PTS policy was not applied to the transport demuxer");
        for (const auto protocol : {static_cast<rkrobot::StreamProtocol>(0), rkrobot::StreamProtocol::Srt})
        {
            bool rejected = false;
            try
            {
                rkrobot::build_pull_graph(options,
                                          protocol,
                                          true,
                                          protocol != rkrobot::StreamProtocol::Srt
                                              ? rkrobot::SrtTiming::PreservePts
                                              : static_cast<rkrobot::SrtTiming>(99));
            }
            catch (const std::invalid_argument&)
            {
                rejected = true;
            }
            require(rejected, "unsupported clock policy was silently ignored");
        }
        std::cout << "SRT timing policy contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
