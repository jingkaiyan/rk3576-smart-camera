#include "gst_dma_camera.hpp"
#include "camera_capture.hpp"
#include <gst/gst.h>
#include <gst/allocators/gstdmabuf.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <iostream>
#include <stdexcept>
#include <chrono>
#include <future>
#include <thread>
#include <vector>
#include <unistd.h>
#include <linux/videodev2.h>
#include <fcntl.h>
#include <sys/mman.h>

namespace
{
struct Observation
{
    GstBuffer* retained{};
    guint64 checksum{}, frames{}, encoded_frames{};
    GstClockTime last{GST_CLOCK_TIME_NONE};
    bool valid{true};
};

guint64 checksum(GstBuffer* buffer)
{
    auto* memory = gst_buffer_peek_memory(buffer, 0);
    const int fd = gst_dmabuf_memory_get_fd(memory);
    dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
    if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync))
    {
        throw std::runtime_error("DMA CPU-read sync failed");
    }
    GstMapInfo map{};
    if (!gst_buffer_map(buffer, &map, GST_MAP_READ))
    {
        throw std::runtime_error("Diagnostic DMA map failed");
    }
    guint64 value = 1469598103934665603ULL;
    for (gsize i = 0; i < map.size; ++i)
    {
        value = (value ^ map.data[i]) * 1099511628211ULL;
    }
    gst_buffer_unmap(buffer, &map);
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
    if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync))
    {
        throw std::runtime_error("DMA CPU-read end sync failed");
    }
    return value;
}

void encoded_handoff(GstElement*, GstBuffer*, GstPad*, gpointer data)
{
    ++static_cast<Observation*>(data)->encoded_frames;
}

void handoff(GstElement*, GstBuffer* buffer, GstPad*, gpointer data)
{
    auto& result = *static_cast<Observation*>(data);
    try
    {
        result.valid =
            result.valid && gst_buffer_n_memory(buffer) == 1
            && gst_is_dmabuf_memory(gst_buffer_peek_memory(buffer, 0))
            && GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(buffer))
            && (!GST_CLOCK_TIME_IS_VALID(result.last) || GST_BUFFER_PTS(buffer) > result.last);
        if (g_strcmp0(g_getenv("RKROBOT_CAMERA_READ_ONLY"), "1") == 0) {
            auto* memory = gst_buffer_peek_memory(buffer, 0);
            const int fd = gst_dmabuf_memory_get_fd(memory);
            result.valid = result.valid && GST_MEMORY_IS_READONLY(memory)
                && (fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY;
            if (!result.retained) {
                void* write_map = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                result.valid = result.valid && write_map == MAP_FAILED;
                if (write_map != MAP_FAILED) munmap(write_map, 4096);
            }
        }
        result.last = GST_BUFFER_PTS(buffer);
        if (!result.retained)
        {
            // The original container will be released after handoff. Its memory
            // must keep the V4L2 lease alive even through a shallow buffer copy.
            result.retained = gst_buffer_copy(buffer);
            result.checksum = checksum(result.retained);
        }
        ++result.frames;
    }
    catch (...)
    {
        result.valid = false;
    }
}

rkvision::CaptureConfig device_config()
{
    rkvision::CaptureConfig config;
    config.device = "/dev/video51";
    config.width = 1920;
    config.height = 1080;
    config.fourcc = V4L2_PIX_FMT_NV12;
    config.api = rkvision::BufferApi::MultiPlanar;
    config.buffers = 8;
    config.export_dmabuf = true;
    config.map_cpu = false;
    return config;
}

guint64 frame_checksum(const rkvision::Frame& frame)
{
    const auto& plane = frame.planes().at(0);
    auto* allocator = gst_dmabuf_allocator_new();
    const int fd = dup(plane.dma_fd);
    auto* memory = fd < 0 ? nullptr : gst_dmabuf_allocator_alloc(allocator, fd, plane.bytes);
    gst_object_unref(allocator);
    if (!memory)
    {
        if (fd >= 0)
        {
            close(fd);
        }
        throw std::runtime_error("Cannot wrap retained frame FD");
    }
    auto* buffer = gst_buffer_new();
    gst_buffer_append_memory(buffer, memory);
    try
    {
        const auto value = checksum(buffer);
        gst_buffer_unref(buffer);
        return value;
    }
    catch (...)
    {
        gst_buffer_unref(buffer);
        throw;
    }
}

void exhausted_pool_cancel(bool worker)
{
    using namespace std::chrono_literals;
    auto camera = rkvision::CameraSession::start(device_config());
    std::vector<rkvision::Frame> held;
    for (unsigned index = 0; index < camera->buffer_count(); ++index)
    {
        held.push_back(camera->next(1000));
    }
    if (worker)
    {
        std::cout << "ready held_buffers=" << held.size() << std::endl;
        std::this_thread::sleep_for(30s); // Parent SIGKILLs this bounded fault-injection worker.
        return;
    }
    bool timed_out = false;
    try
    {
        camera->next(30);
    }
    catch (const rkvision::CaptureTimeout&)
    {
        timed_out = true;
    }
    if (!timed_out)
    {
        throw std::runtime_error("Exhausted pool unexpectedly produced another frame");
    }
    const auto original = frame_checksum(held.front());
    auto waiting = std::async(std::launch::async,
                              [&]
                              {
                                  try
                                  {
                                      camera->next(3000);
                                      return false;
                                  }
                                  catch (const rkvision::CaptureCancelled&)
                                  {
                                      return true;
                                  }
                              });
    std::this_thread::sleep_for(25ms);
    if (waiting.wait_for(0ms) != std::future_status::timeout)
    {
        throw std::runtime_error("Exhausted-pool consumer did not block");
    }
    const auto started = std::chrono::steady_clock::now();
    camera->stop();
    if (waiting.wait_for(1s) != std::future_status::ready || !waiting.get())
    {
        throw std::runtime_error("STREAMOFF did not cancel the blocked consumer");
    }
    const auto cancel_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
            .count();
    if (cancel_ms > 1000)
    {
        throw std::runtime_error("STREAMOFF cancellation exceeded one second");
    }
    camera.reset();
    if (frame_checksum(held.front()) != original)
    {
        throw std::runtime_error("Retained frame changed after stop");
    }
    held.clear();
    // Final lease release must allow a fresh pool on the same capture node.
    auto reopened = rkvision::CameraSession::start(device_config());
    for (unsigned index = 0; index < 30; ++index)
    {
        reopened->next(1000);
    }
    reopened->stop();
    std::cout << "exhausted_pool=8 timeout=true cancelled=true cancel_ms=" << cancel_ms
              << " retained_contents=true reopen_frames=30\n";
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    try
    {
        const bool worker = argc == 2 && std::string(argv[1]) == "--hold-pool";
        const bool pool_only = argc == 2 && std::string(argv[1]) == "--pool-cancel";
        exhausted_pool_cancel(worker);
        if (worker || pool_only)
        {
            return 0;
        }
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    if (!rkrobot::register_dma_camera())
    {
        return 1;
    }
    bool passed = true;
    for (const auto* graph : {"rkdmacamerasrc device=/dev/not-supported ! fakesink",
                              "rkdmacamerasrc width=1280 height=1080 ! fakesink"})
    {
        auto* invalid = gst_parse_launch(graph, nullptr);
        passed =
            passed && gst_element_set_state(invalid, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE;
        gst_element_set_state(invalid, GST_STATE_NULL);
        gst_object_unref(invalid);
    }
    for (int cycle = 0; cycle < 2; ++cycle)
    {
        Observation result;
        const char* graph = cycle == 0
            ? "rkdmacamerasrc width=1920 height=1080 num-buffers=70 ! fakesink "
              "name=sink sync=false signal-handoffs=true enable-last-sample=false"
            : "rkdmacamerasrc width=3840 height=2160 num-buffers=70 ! tee name=t "
              "t. ! queue ! fakesink name=sink sync=false signal-handoffs=true enable-last-sample=false "
              "t. ! queue ! mpph265enc ! h265parse ! fakesink name=encoded sync=false "
              "signal-handoffs=true enable-last-sample=false";
        auto* pipeline = gst_parse_launch(graph, nullptr);
        auto* encoded = gst_bin_get_by_name(GST_BIN(pipeline), "encoded");
        if (encoded) {
            g_signal_connect(encoded, "handoff", G_CALLBACK(encoded_handoff), &result);
            gst_object_unref(encoded);
        }
        auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
        g_signal_connect(sink, "handoff", G_CALLBACK(handoff), &result);
        auto* bus = gst_element_get_bus(pipeline);
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        auto* message = gst_bus_timed_pop_filtered(
            bus, 8 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        try
        {
            passed = passed && message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS
                     && result.valid && result.frames == 70 && result.retained
                     && (cycle == 0 || result.encoded_frames == 70)
                     && checksum(result.retained) == result.checksum;
            gst_element_set_state(pipeline, GST_STATE_NULL);
            // Camera stopped, but retained DMA memory and contents remain valid.
            passed = passed && checksum(result.retained) == result.checksum;
        }
        catch (...)
        {
            passed = false;
        }
        gst_element_set_state(pipeline, GST_STATE_NULL);
        if (message)
        {
            gst_message_unref(message);
        }
        if (result.retained)
        {
            gst_buffer_unref(result.retained);
        }
        gst_object_unref(bus);
        gst_object_unref(sink);
        gst_object_unref(pipeline);
        std::cout << "cycle=" << cycle << " frames=" << result.frames
                  << " encoded_frames=" << result.encoded_frames << " passed=" << passed
                  << '\n';
    }
    // CPU reads above are explicit validation only, never the production source.
    return passed ? 0 : 1;
}
