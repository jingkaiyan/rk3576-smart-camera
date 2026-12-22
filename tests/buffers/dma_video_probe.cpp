#include "dma_frame_ipc.hpp"
#include "gst_mpp_backend.hpp"
#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <csignal>

namespace
{
std::atomic<unsigned> frames{0};
std::atomic<unsigned> non_dma{0};
std::atomic<unsigned> encoded{0}, transported{0};
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

GstPadProbeReturn count(GstPad*, GstPadProbeInfo* info, gpointer data)
{
    auto& counter = *static_cast<std::atomic<unsigned>*>(data);
    counter += GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST
                   ? gst_buffer_list_length(GST_PAD_PROBE_INFO_BUFFER_LIST(info))
                   : 1;
    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn inspect(GstPad*, GstPadProbeInfo* info, gpointer)
{
    auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    ++frames;
    if (gst_buffer_n_memory(buffer) != 1
        || !gst_is_dmabuf_memory(gst_buffer_peek_memory(buffer, 0)))
    {
        ++non_dma;
    }
    return GST_PAD_PROBE_OK;
}
} // namespace

// Video only: this probe never opens a microphone. An optional SRT URI enables
// the same hardware encoder and transport elements used by the application.
int main(int argc, char** argv)
{
    if (argc < 3 || argc > 4)
    {
        std::cerr << "usage: dma_video_probe SOCKET SECONDS [SRT_URI]\n";
        return 2;
    }
    GstElement* pipeline = nullptr;
    bool failed = false;
    try
    {
        const auto seconds = std::stoul(argv[2]);
        if (seconds > 60)
        {
            throw std::runtime_error("Invalid duration");
        }
        g_setenv("RKROBOT_DMA_SOCKET", argv[1], TRUE);
        gst_init(nullptr, nullptr);
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        rkrobot::ensure_mpp_color_backend();
        if (!rkrobot::dmaipc::register_source())
        {
            throw std::runtime_error("IPC source unavailable");
        }
        std::string graph = "rkdmaipcsrc name=camera ! ";
        graph += argc == 4 ? "mpph265enc name=encoder bps=4000000 gop=60 max-pending=2 "
                             "allow-unaligned-vstride=true ! "
                             "h265parse config-interval=-1 ! "
                             "video/x-h265,stream-format=byte-stream,alignment=au ! "
                             "mpegtsmux alignment=7 ! srtsink name=transport sync=false async=false"
                           : "fakesink sync=false async=false enable-last-sample=false";
        GError* error = nullptr;
        pipeline = gst_parse_launch(graph.c_str(), &error);
        if (error)
        {
            const std::string message = error->message;
            g_error_free(error);
            throw std::runtime_error(message);
        }
        if (!pipeline)
        {
            throw std::runtime_error("Cannot construct pipeline");
        }
        if (argc == 4)
        {
            auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), "transport");
            g_object_set(sink, "uri", argv[3], nullptr);
            auto* pad = gst_element_get_static_pad(sink, "sink");
            gst_pad_add_probe(pad,
                              static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER
                                                           | GST_PAD_PROBE_TYPE_BUFFER_LIST),
                              count,
                              &transported,
                              nullptr);
            gst_object_unref(pad);
            gst_object_unref(sink);
            auto* encoder = gst_bin_get_by_name(GST_BIN(pipeline), "encoder");
            pad = gst_element_get_static_pad(encoder, "src");
            gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count, &encoded, nullptr);
            gst_object_unref(pad);
            gst_object_unref(encoder);
        }
        auto* camera = gst_bin_get_by_name(GST_BIN(pipeline), "camera");
        auto* pad = gst_element_get_static_pad(camera, "src");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, inspect, nullptr, nullptr);
        gst_object_unref(pad);
        gst_object_unref(camera);
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            throw std::runtime_error("IPC pipeline start failed");
        }
        auto* bus = gst_element_get_bus(pipeline);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        auto next_progress = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        GstMessage* message = nullptr;
        while (!interrupted && (!seconds || std::chrono::steady_clock::now() < deadline))
        {
            message = gst_bus_timed_pop_filtered(bus, 100 * GST_MSECOND, GST_MESSAGE_ERROR);
            if (message)
            {
                break;
            }
            if (std::chrono::steady_clock::now() >= next_progress)
            {
                std::cout << "event=video_progress frames=" << frames << " encoded=" << encoded
                          << " transported=" << transported << std::endl;
                next_progress = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            }
        }
        gst_object_unref(bus);
        if (message)
        {
            GError* detail = nullptr;
            gst_message_parse_error(message, &detail, nullptr);
            std::cerr << detail->message << '\n';
            g_error_free(detail);
            gst_message_unref(message);
            failed = true;
        }
        if (!failed && argc == 4)
        {
            // Flush the encoder and TS muxer before closing the live socket.
            gst_element_send_event(pipeline, gst_event_new_eos());
            bus = gst_element_get_bus(pipeline);
            message = gst_bus_timed_pop_filtered(
                bus,
                3 * GST_SECOND,
                static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
            failed = !message || GST_MESSAGE_TYPE(message) != GST_MESSAGE_EOS;
            if (message)
            {
                gst_message_unref(message);
            }
            gst_object_unref(bus);
            // The SRT library has its own send queue beyond GstBaseSink EOS.
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        failed = true;
    }
    if (pipeline)
    {
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
    }
    std::cout << "frames=" << frames << " non_dma=" << non_dma << " encoded=" << encoded
              << " transported=" << transported << std::endl;
    return failed || (!interrupted && frames == 0) || non_dma != 0
                   || (argc == 4 && (encoded == 0 || transported == 0))
               ? 1
               : 0;
}
