#include "camera_capture.hpp"
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <linux/videodev2.h>
#include <optional>
#include <stdexcept>
#include <string>

namespace
{
unsigned camera_mappings()
{
    std::ifstream maps("/proc/self/maps");
    if (!maps)
    {
        throw std::runtime_error("Cannot read process mappings");
    }
    unsigned count = 0;
    for (std::string line; std::getline(maps, line);)
    {
        count += line.find("/dev/video51") != std::string::npos;
    }
    return count;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc != 2 || (std::string(argv[1]) != "mapped" && std::string(argv[1]) != "device"))
        {
            throw std::runtime_error("Usage: camera_device_access_probe mapped|device");
        }
        rkvision::CaptureConfig config;
        config.device = "/dev/video51";
        config.width = 1920;
        config.height = 1080;
        config.fourcc = V4L2_PIX_FMT_NV12;
        config.buffers = 8;
        config.api = rkvision::BufferApi::MultiPlanar;
        config.export_dmabuf = true;
        config.map_cpu = std::string(argv[1]) == "mapped";
        const auto before = camera_mappings();
        auto camera = rkvision::CameraSession::start(config);
        const auto during = camera_mappings();
        if (during != before + (config.map_cpu ? camera->buffer_count() : 0))
        {
            throw std::runtime_error("Unexpected capture VMA count");
        }
        unsigned previous = 0;
        std::optional<rkvision::Frame> retained;
        for (unsigned i = 0; i < 120; ++i)
        {
            auto frame = camera->next(1000);
            if ((i && frame.info().sequence != previous + 1)
                || (frame.info().flags & V4L2_BUF_FLAG_ERROR))
            {
                throw std::runtime_error("Capture sequence gap or error");
            }
            previous = frame.info().sequence;
            for (const auto& plane : frame.planes())
            {
                if (plane.dma_fd < 0 || plane.bytes == 0
                    || bool(plane.data) != config.map_cpu
                    || bool(plane.mapped_size) != config.map_cpu)
                {
                    throw std::runtime_error("Invalid access mode or exported payload");
                }
            }
            if (!retained)
            {
                retained.emplace(std::move(frame));
            }
        }
        camera->stop();
        camera.reset();
        if (fcntl(retained->planes()[0].dma_fd, F_GETFD) < 0 || camera_mappings() != during)
        {
            throw std::runtime_error("Stopped camera lost retained frame ownership");
        }
        retained.reset();
        if (camera_mappings() != before)
        {
            throw std::runtime_error("Capture VMA leaked after final lease release");
        }
        std::cout << "mode=" << argv[1] << " frames=120 sequence_gaps=0 capture_vmas="
                  << during - before << " final_vmas=" << camera_mappings() - before
                  << " retained_fd_valid=true\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
