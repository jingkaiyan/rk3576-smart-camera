#include "camera_capture.hpp"
#include <linux/dma-buf.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <fstream>
#include <iostream>
#include <stdexcept>

int main(int argc, char** argv)
{
    try {
        if (argc != 2 || (std::string(argv[1]) != "/dev/video51"
                          && std::string(argv[1]) != "/dev/video52"))
            throw std::runtime_error("Only validated ISP nodes are allowed");
        const int sensor = open("/dev/v4l-subdev9", O_RDONLY | O_CLOEXEC);
        v4l2_control pattern{};
        pattern.id = V4L2_CID_TEST_PATTERN;
        const bool confirmed = sensor >= 0 && ioctl(sensor, VIDIOC_G_CTRL, &pattern) == 0
                               && pattern.value == 2;
        if (sensor >= 0) close(sensor);
        if (!confirmed) throw std::runtime_error("Internal white pattern is not selected");
        rkvision::CaptureConfig config;
        config.device = argv[1]; config.width = 1920; config.height = 1080;
        config.fourcc = V4L2_PIX_FMT_NV12;
        config.api = rkvision::BufferApi::MultiPlanar;
        config.export_dmabuf = true; config.buffers = 8;
        auto camera = rkvision::CameraSession::start(config);
        for (int i = 0; i < 12; ++i) { auto discard = camera->next(2000); }
        auto frame = camera->next(2000);
        for (const auto* source : {"/proc/rkisp-vir2", "/proc/rkcif-mipi-lvds3"}) {
            std::ifstream input(source);
            if (input) {
                std::ofstream status(std::string(argv[1]).substr(5) + "-" + std::string(source).substr(6) + ".txt");
                status << input.rdbuf();
            }
        }
        const auto& format = camera->device().current;
        const auto& plane = frame.planes().at(0);
        if (format.fourcc != V4L2_PIX_FMT_NV12 || plane.bytes < plane.stride * format.height)
            throw std::runtime_error("Unexpected NV12 layout");
        dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
        if (ioctl(plane.dma_fd, DMA_BUF_IOCTL_SYNC, &sync))
            throw std::runtime_error("CPU read synchronization failed");
        std::ofstream output(std::string(argv[1]).substr(5) + "-white.pgm", std::ios::binary);
        output << "P5\n" << format.width << " " << format.height << "\n255\n";
        unsigned dark = 0;
        for (unsigned y = 0; y < format.height; ++y) {
            const auto* row = reinterpret_cast<const unsigned char*>(plane.data) + y * plane.stride;
            output.write(reinterpret_cast<const char*>(row), format.width);
            for (unsigned x = 0; x < format.width; ++x) dark += row[x] < 128;
        }
        sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
        if (ioctl(plane.dma_fd, DMA_BUF_IOCTL_SYNC, &sync))
            throw std::runtime_error("CPU read completion failed");
        std::cout << "{\"width\":" << format.width << ",\"height\":" << format.height
                  << ",\"stride\":" << plane.stride << ",\"dark_pixels\":" << dark << "}\n";
        return output ? 0 : 1;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
