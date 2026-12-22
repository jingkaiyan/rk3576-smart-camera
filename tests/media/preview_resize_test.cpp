#include "gst_preview_resize.hpp"
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <linux/dma-heap.h>
#include <linux/dma-buf.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool value, const char* reason)
{
    if (!value)
    {
        throw std::runtime_error(reason);
    }
}

void sync_fd(int fd, guint64 flags)
{
    dma_buf_sync sync{flags};
    require(ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) == 0, "DMA sync failed");
}

GstBuffer* fixture(unsigned width, unsigned height)
{
    const int heap = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
    require(heap >= 0, "DMA heap unavailable");
    const unsigned pitch = width + 16;
    dma_heap_allocation_data allocation{};
    allocation.len = pitch * height * 3 / 2;
    allocation.fd_flags = O_RDWR | O_CLOEXEC;
    const int status = ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &allocation);
    close(heap);
    require(status == 0, "Fixture allocation failed");
    auto* data = static_cast<unsigned char*>(
        mmap(nullptr, allocation.len, PROT_WRITE | PROT_READ, MAP_SHARED, allocation.fd, 0));
    require(data != MAP_FAILED, "Fixture mmap failed");
    sync_fd(allocation.fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
    std::memset(data, 0xee, allocation.len);
    for (unsigned row = 0; row < height; ++row)
    {
        std::memset(data + row * pitch, 90, width);
    }
    for (unsigned row = 0; row < height / 2; ++row)
    {
        for (unsigned col = 0; col < width; col += 2)
        {
            data[pitch * height + row * pitch + col] = 70;
            data[pitch * height + row * pitch + col + 1] = 180;
        }
    }
    sync_fd(allocation.fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
    munmap(data, allocation.len);
    auto* allocator = gst_dmabuf_allocator_new();
    auto* buffer = gst_buffer_new();
    gst_buffer_append_memory(buffer,
                             gst_dmabuf_allocator_alloc(allocator, allocation.fd, allocation.len));
    gst_object_unref(allocator);
    gsize offsets[GST_VIDEO_MAX_PLANES] = {0, pitch * height};
    gint strides[GST_VIDEO_MAX_PLANES] = {static_cast<int>(pitch), static_cast<int>(pitch)};
    gst_buffer_add_video_meta_full(buffer,
                                   GST_VIDEO_FRAME_FLAG_NONE,
                                   GST_VIDEO_FORMAT_NV12,
                                   width,
                                   height,
                                   2,
                                   offsets,
                                   strides);
    GST_BUFFER_PTS(buffer) = 123 * GST_MSECOND;
    GST_BUFFER_DURATION(buffer) = GST_SECOND / 30;
    return buffer;
}

void check(unsigned width, unsigned height, bool reject_cpu)
{
    auto* pipeline = gst_parse_launch(
        "appsrc name=input ! rkpreviewresize name=resize ! appsink name=output sync=false",
        nullptr);
    auto* input = gst_bin_get_by_name(GST_BIN(pipeline), "input");
    auto* output = gst_bin_get_by_name(GST_BIN(pipeline), "output");
    auto* resize = gst_bin_get_by_name(GST_BIN(pipeline), "resize");
    auto* caps = gst_caps_new_simple("video/x-raw",
                                     "format",
                                     G_TYPE_STRING,
                                     "NV12",
                                     "width",
                                     G_TYPE_INT,
                                     static_cast<int>(width),
                                     "height",
                                     G_TYPE_INT,
                                     static_cast<int>(height),
                                     "framerate",
                                     GST_TYPE_FRACTION,
                                     30,
                                     1,
                                     "pixel-aspect-ratio",
                                     GST_TYPE_FRACTION,
                                     1,
                                     1,
                                     "interlace-mode",
                                     G_TYPE_STRING,
                                     "progressive",
                                     "colorimetry",
                                     G_TYPE_STRING,
                                     "1:3:5:1",
                                     nullptr);
    gst_app_src_set_caps(GST_APP_SRC(input), caps);
    gst_caps_unref(caps);
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    auto* source = reject_cpu ? gst_buffer_new_allocate(nullptr, width * height * 3 / 2, nullptr)
                              : fixture(width, height);
    gst_app_src_push_buffer(GST_APP_SRC(input), source);
    gst_app_src_end_of_stream(GST_APP_SRC(input));
    auto* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(output), 3 * GST_SECOND);
    bool passed = sample != nullptr;
    if (reject_cpu)
    {
        auto* bus = gst_element_get_bus(pipeline);
        auto* message = gst_bus_timed_pop_filtered(bus, GST_SECOND, GST_MESSAGE_ERROR);
        GError* error = nullptr;
        if (message)
        {
            gst_message_parse_error(message, &error, nullptr);
        }
        passed = sample == nullptr && error
                 && std::string(error->message).find("requires validated single-FD")
                        != std::string::npos;
        if (error)
        {
            g_error_free(error);
        }
        if (message)
        {
            gst_message_unref(message);
        }
        gst_object_unref(bus);
    }
    if (sample && !reject_cpu)
    {
        auto* result = gst_sample_get_buffer(sample);
        auto* memory = gst_buffer_peek_memory(result, 0);
        passed = passed && gst_buffer_n_memory(result) == 1 && gst_is_dmabuf_memory(memory)
                 && GST_BUFFER_PTS(result) == 123 * GST_MSECOND
                 && GST_BUFFER_DURATION(result) == GST_SECOND / 30;
        GstVideoInfo info{};
        passed = passed && gst_video_info_from_caps(&info, gst_sample_get_caps(sample))
                 && info.colorimetry.range == GST_VIDEO_COLOR_RANGE_0_255
                 && info.colorimetry.matrix == GST_VIDEO_COLOR_MATRIX_BT709;
        const int fd = gst_dmabuf_memory_get_fd(memory);
        sync_fd(fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
        const auto* data = static_cast<const unsigned char*>(
            mmap(nullptr, 1280 * 720 * 3 / 2, PROT_READ, MAP_SHARED, fd, 0));
        require(data != MAP_FAILED, "Diagnostic output mmap failed");
        for (unsigned i = 0; i < 1280 * 720; ++i)
        {
            passed = passed && data[i] == 90;
        }
        for (unsigned i = 0; i < 1280 * 360; ++i)
        {
            passed = passed && data[1280 * 720 + i] == (i % 2 ? 180 : 70);
        }
        munmap(const_cast<unsigned char*>(data), 1280 * 720 * 3 / 2);
        sync_fd(fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
        guint64 maps = 0, frames = 0;
        g_object_get(resize, "dma-frames", &frames, "cpu-map-attempts", &maps, nullptr);
        passed = passed && frames == 1 && maps == 0;
        GstMapInfo denied{};
        const bool mapped = gst_buffer_map(result, &denied, GST_MAP_READ);
        if (mapped)
        {
            gst_buffer_unmap(result, &denied);
        }
        passed = passed && !mapped;
        g_object_get(resize, "cpu-map-attempts", &maps, nullptr);
        passed = passed && maps > 0;
    }
    if (sample)
    {
        gst_sample_unref(sample);
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(input);
    gst_object_unref(output);
    gst_object_unref(resize);
    gst_object_unref(pipeline);
    require(passed, "DMA pixels/metadata/map rejection contract failed");
    std::cout << width << 'x' << height << " cpu-input-rejected=" << reject_cpu << " passed\n";
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    try
    {
        require(rkrobot::register_preview_resize(), "RGA registration failed");
        check(1280, 720, false);
        check(1920, 1080, false);
        check(3840, 2160, false);
        check(1920, 1080, true);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
