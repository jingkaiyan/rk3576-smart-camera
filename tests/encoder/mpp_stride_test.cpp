#include "gst_mpp_backend.hpp"
#include <gst/allocators/gstdmabuf.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
constexpr unsigned width = 1920, height = 1080, frame_count = 30;
constexpr unsigned visible_bytes = width * height * 3 / 2;
constexpr unsigned allocation_bytes = width * 1088 * 3 / 2;

void require(bool value, const char* text)
{
    if (!value)
    {
        throw std::runtime_error(text);
    }
}

struct DmaAllocation
{
    int fd{-1};
    void* data{MAP_FAILED};

    ~DmaAllocation()
    {
        if (data != MAP_FAILED)
        {
            munmap(data, allocation_bytes);
        }
        if (fd >= 0)
        {
            close(fd);
        }
    }
};

GstBuffer* make_frame(GstAllocator* allocator, unsigned frame, std::ofstream& reference)
{
    const int heap = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
    require(heap >= 0, "Cannot open DMA heap");
    dma_heap_allocation_data request{};
    request.len = allocation_bytes;
    request.fd_flags = O_RDWR | O_CLOEXEC;
    const int allocated = ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &request);
    close(heap);
    require(allocated == 0, "DMA allocation failed");
    DmaAllocation memory;
    memory.fd = request.fd;
    memory.data = mmap(nullptr, allocation_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, memory.fd, 0);
    require(memory.data != MAP_FAILED, "DMA mmap failed");
    dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE};
    require(ioctl(memory.fd, DMA_BUF_IOCTL_SYNC, &sync) == 0, "CPU write sync failed");
    auto* bytes = static_cast<unsigned char*>(memory.data);
    std::memset(bytes, 0, allocation_bytes);
    for (unsigned y = 0; y < height; ++y)
    {
        for (unsigned x = 0; x < width; ++x)
        {
            bytes[y * width + x] = 32 + ((x / 32 + y / 32 + frame * 3) % 160);
        }
    }
    for (unsigned y = 0; y < height / 2; ++y)
    {
        for (unsigned x = 0; x < width; x += 2)
        {
            bytes[width * height + y * width + x] = 64 + ((x / 64 + frame) % 64);
            bytes[width * height + y * width + x + 1] = 128 + ((y / 16 + frame) % 64);
        }
    }
    reference.write(reinterpret_cast<const char*>(bytes), visible_bytes);
    require(bool(reference), "Reference write failed");
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE;
    require(ioctl(memory.fd, DMA_BUF_IOCTL_SYNC, &sync) == 0, "CPU write end sync failed");
    auto* payload = gst_dmabuf_allocator_alloc(allocator, memory.fd, visible_bytes);
    require(payload != nullptr, "Cannot wrap DMA buffer");
    memory.fd = -1; // GstMemory now owns the FD.
    auto* buffer = gst_buffer_new();
    gst_buffer_append_memory(buffer, payload);
    gsize offsets[GST_VIDEO_MAX_PLANES] = {0, width * height};
    gint strides[GST_VIDEO_MAX_PLANES] = {width, width};
    gst_buffer_add_video_meta_full(buffer,
                                   GST_VIDEO_FRAME_FLAG_NONE,
                                   GST_VIDEO_FORMAT_NV12,
                                   width,
                                   height,
                                   2,
                                   offsets,
                                   strides);
    GST_BUFFER_PTS(buffer) = frame * GST_SECOND / 30;
    GST_BUFFER_DURATION(buffer) = GST_SECOND / 30;
    return buffer;
}
} // namespace

int main(int argc, char** argv)
{
    GstElement* pipeline = nullptr;
    GstElement* input = nullptr;
    GstAllocator* allocator = nullptr;
    try
    {
        require(argc == 4
                    && (std::string(argv[1]) == "default" || std::string(argv[1]) == "direct"),
                "Usage: mpp_stride_test default|direct OUTPUT.h265 REFERENCE.nv12");
        gst_init(nullptr, nullptr);
        rkrobot::ensure_mpp_color_backend();
        pipeline = gst_parse_launch(
            "appsrc name=input format=time block=true max-buffers=4 "
            "caps=video/x-raw,format=NV12,width=1920,height=1080,framerate=30/"
            "1,colorimetry=1:3:5:1 "
            "! mpph265enc name=encoder bps=12000000 gop=30 max-pending=4 "
            "! h265parse config-interval=-1 ! video/x-h265,stream-format=byte-stream,alignment=au "
            "! filesink name=out sync=false",
            nullptr);
        require(pipeline != nullptr, "Fixture graph unavailable");
        auto* encoder = gst_bin_get_by_name(GST_BIN(pipeline), "encoder");
        gboolean original = TRUE;
        g_object_get(encoder, "allow-unaligned-vstride", &original, nullptr);
        require(!original, "Stride opt-in default unexpectedly enabled");
        g_object_set(encoder, "allow-unaligned-vstride", std::string(argv[1]) == "direct", nullptr);
        gst_object_unref(encoder);
        auto* independent = gst_element_factory_make("mpph265enc", nullptr);
        gboolean inherited = TRUE;
        g_object_get(independent, "allow-unaligned-vstride", &inherited, nullptr);
        gst_object_unref(independent);
        require(!inherited, "Stride policy leaked into another encoder instance");
        auto* output = gst_bin_get_by_name(GST_BIN(pipeline), "out");
        g_object_set(output, "location", argv[2], nullptr);
        gst_object_unref(output);
        input = gst_bin_get_by_name(GST_BIN(pipeline), "input");
        allocator = gst_dmabuf_allocator_new();
        std::ofstream reference(argv[3], std::ios::binary | std::ios::trunc);
        require(bool(reference), "Cannot open reference file");
        require(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "Fixture failed to start");
        for (unsigned frame = 0; frame < frame_count; ++frame)
        {
            auto* buffer = make_frame(allocator, frame, reference);
            require(gst_app_src_push_buffer(GST_APP_SRC(input), buffer) == GST_FLOW_OK,
                    "Fixture input rejected");
        }
        require(gst_app_src_end_of_stream(GST_APP_SRC(input)) == GST_FLOW_OK, "EOS failed");
        auto* bus = gst_element_get_bus(pipeline);
        auto* message = gst_bus_timed_pop_filtered(
            bus, 15 * GST_SECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        const bool completed = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
        if (message)
        {
            gst_message_unref(message);
        }
        gst_object_unref(bus);
        require(completed, "Encoder did not finish cleanly");
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(input);
        gst_object_unref(pipeline);
        gst_object_unref(allocator);
        std::cout << "mode=" << argv[1] << " frames=" << frame_count << " EOS=true\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(pipeline);
        }
        if (input)
        {
            gst_object_unref(input);
        }
        if (allocator)
        {
            gst_object_unref(allocator);
        }
        std::cerr << error.what() << '\n';
        return 1;
    }
}
