#include "camera_capture.hpp"
#include <im2d.hpp>
#include <linux/dma-heap.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <iostream>
#include <stdexcept>

int main()
{
    int heap = -1, output = -1;
    try
    {
        rkvision::CaptureConfig config;
        config.device = "/dev/video51";
        config.width = 3840;
        config.height = 2160;
        config.fourcc = V4L2_PIX_FMT_NV12;
        config.api = rkvision::BufferApi::MultiPlanar;
        config.export_dmabuf = true;
        config.buffers = 8;
        auto camera = rkvision::CameraSession::start(config);
        const auto& format = camera->device().current;
        if (format.fourcc != V4L2_PIX_FMT_NV12 || format.strides.size() != 1)
        {
            throw std::runtime_error("Camera did not provide continuous single-FD NV12");
        }
        heap = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
        if (heap < 0)
        {
            throw std::runtime_error("Cannot open DMA heap");
        }
        dma_heap_allocation_data allocation{};
        allocation.len = 1280 * 720 * 3 / 2;
        allocation.fd_flags = O_RDWR | O_CLOEXEC;
        if (ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &allocation))
        {
            throw std::runtime_error("Cannot allocate RGA output");
        }
        output = allocation.fd;
        for (int index = 0; index < 120; ++index)
        {
            auto frame = camera->next(1000);
            if (frame.planes().size() != 1 || frame.planes()[0].dma_fd < 0
                || frame.planes()[0].data_offset != 0)
            {
                throw std::runtime_error("Invalid DMA plane");
            }
            auto input = wrapbuffer_fd_t(frame.planes()[0].dma_fd,
                                         3840,
                                         2160,
                                         format.strides[0],
                                         2160,
                                         RK_FORMAT_YCbCr_420_SP);
            auto target = wrapbuffer_fd_t(output, 1280, 720, 1280, 720, RK_FORMAT_YCbCr_420_SP);
            const auto result = imresize(input, target);
            if (result != IM_STATUS_SUCCESS)
            {
                throw std::runtime_error("FD-to-FD RGA resize failed: " + std::to_string(result));
            }
        }
        camera->stop();
        std::cout << "120 continuous NV12 camera DMA-BUF -> RGA -> DMA heap operations passed; no "
                     "pixel reads/copies\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        if (output >= 0)
        {
            close(output);
        }
        if (heap >= 0)
        {
            close(heap);
        }
        return 1;
    }
    close(output);
    close(heap);
    return 0;
}
