#include "thread_policy.hpp"
#include "jpeg_preview.hpp"
#include "jpeg_format.hpp"
#include "shared_video_source.hpp"
#include <gst/app/gstappsink.h>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace rkrobot
{
namespace
{
struct Sample
{
    GstSample* value{};
    GstMapInfo map{};
    bool mapped{};

    ~Sample()
    {
        if (mapped)
        {
            gst_buffer_unmap(gst_sample_get_buffer(value), &map);
        }
        if (value)
        {
            gst_sample_unref(value);
        }
    }
};
} // namespace

struct JpegPreview::Impl
{
    GstElement* pipeline{};
    GstElement* sink{};
    std::thread worker;
    std::atomic<bool> stopping{false};
    mutable std::mutex mutex;
    JpegPreviewState current;

    void stop()
    {
        stopping = true;
        if (worker.joinable())
        {
            worker.join();
        }
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
        }
        if (sink)
        {
            gst_object_unref(sink);
            sink = nullptr;
        }
        if (pipeline)
        {
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
        std::lock_guard<std::mutex> lock(mutex);
        current.active = false;
        current.latest.reset(); // Never return an old generation after stopping.
    }

    void run() noexcept
    {
        try
        {
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!stopping)
            {
                Sample sample;
                sample.value = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 100 * GST_MSECOND);
                if (!sample.value)
                {
                    auto* bus = gst_element_get_bus(pipeline);
                    auto* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
                    gst_object_unref(bus);
                    if (message)
                    {
                        GError* error = nullptr;
                        gst_message_parse_error(message, &error, nullptr);
                        const std::string text =
                            error ? error->message : "JPEG preview pipeline error";
                        g_clear_error(&error);
                        gst_message_unref(message);
                        throw std::runtime_error(text);
                    }
                    if (std::chrono::steady_clock::now() > deadline)
                    {
                        throw std::runtime_error("JPEG preview input stalled");
                    }
                    continue;
                }
                auto* buffer = gst_sample_get_buffer(sample.value);
                sample.mapped = buffer && gst_buffer_map(buffer, &sample.map, GST_MAP_READ);
                if (!sample.mapped || sample.map.size < 4 || sample.map.size > 2 * 1024 * 1024
                    || sample.map.data[0] != 0xff || sample.map.data[1] != 0xd8)
                {
                    throw std::runtime_error("Invalid JPEG preview output");
                }
                auto frame = std::make_shared<JpegFrame>();
                frame->bytes.assign(sample.map.data, sample.map.data + sample.map.size);
                frame->completed = std::chrono::steady_clock::now();
                deadline = frame->completed + std::chrono::seconds(3);
                std::lock_guard<std::mutex> lock(mutex);
                frame->sequence = ++current.frames;
                current.latest = std::move(frame);
            }
        }
        catch (const std::exception& error)
        {
            std::lock_guard<std::mutex> lock(mutex);
            current.error = error.what();
            current.latest.reset();
        }
    }
};

JpegPreview::JpegPreview()
    : impl_(std::make_unique<Impl>())
{
}

JpegPreview::~JpegPreview()
{
    impl_->stop();
}

void JpegPreview::start(const std::shared_ptr<SharedVideoSource>& source, unsigned fps)
{
    impl_->stop();
    if (fps < 1 || fps > 5)
    {
        throw std::invalid_argument("JPEG preview rate must be between 1 and 5");
    }
    if (!source)
    {
        throw std::invalid_argument("JPEG preview requires the shared source");
    }
    try
    {
        GError* error = nullptr;
        // The RGB intermediate makes range conversion explicit; full-range
        // I420 keeps the resulting YCbCr JPEG compatible with standard decoders.
        const std::string graph =
            ("appsrc name=camera ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 "
             "leaky=downstream "
             "! videorate drop-only=true max-rate="
             + std::to_string(fps) + " ! video/x-raw,framerate=" + std::to_string(fps)
             + "/1 "
               "! videoscale add-borders=true ! "
               "video/x-raw,width=640,height=360,pixel-aspect-ratio=1/1 "
               "! videoconvert ! video/x-raw,format=RGB ! videoconvert ! "
             + jpeg_input_caps()
             + " ! jpegenc quality=75 "
               "! appsink name=jpeg sync=false max-buffers=1 drop=true");
        impl_->pipeline = gst_parse_launch(graph.c_str(), &error);
        if (error || !impl_->pipeline)
        {
            const std::string text = error ? error->message : "Cannot create JPEG preview";
            g_clear_error(&error);
            throw std::runtime_error(text);
        }
        impl_->sink = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "jpeg");
        if (!impl_->sink)
        {
            throw std::runtime_error("JPEG preview sink missing");
        }
        source->attach(impl_->pipeline);
        if (gst_element_set_state(impl_->pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            throw std::runtime_error("JPEG preview could not start");
        }
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->current = {};
            impl_->current.active = true;
        }
        impl_->stopping = false;
        impl_->worker = std::thread(
            [this]
            {
                threads::apply(threads::Role::Snapshot);
                impl_->run();
            });
    }
    catch (...)
    {
        impl_->stop();
        throw;
    }
}

void JpegPreview::stop()
{
    impl_->stop();
}

JpegPreviewState JpegPreview::state() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->current;
}
} // namespace rkrobot
