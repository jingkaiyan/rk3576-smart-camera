#include "gst_shared_consumer.hpp"
#include "shared_video_source.hpp"
#include <stdexcept>
#include <string>

namespace rkrobot
{
GstSharedConsumer::GstSharedConsumer()
{
    GError* error = nullptr;
    pipeline_ = gst_parse_launch(
        "appsrc name=camera ! queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 ! "
        "videoconvert ! video/x-raw,format=GRAY8 ! "
        "fakesink name=video signal-handoffs=true sync=false async=false "
        "appsrc name=microphone ! queue max-size-buffers=32 max-size-bytes=0 max-size-time=0 ! "
        "fakesink name=audio signal-handoffs=true sync=false async=false",
        &error);
    if (error || !pipeline_)
    {
        const std::string detail = error ? error->message : "Consumer graph missing";
        g_clear_error(&error);
        if (pipeline_)
        {
            gst_object_unref(pipeline_);
        }
        throw std::runtime_error(detail);
    }
}

GstSharedConsumer::~GstSharedConsumer()
{
    stop();
    gst_object_unref(pipeline_);
}

void GstSharedConsumer::start(const std::shared_ptr<SharedVideoSource>& source)
{
    if (started_)
    {
        throw std::logic_error("Diagnostic consumer already started");
    }
    source->attach(pipeline_);
    source->attach_audio(pipeline_);
    if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    {
        throw std::runtime_error("Shared consumer could not start");
    }
    started_ = true;
}

void GstSharedConsumer::stop()
{
    gst_element_set_state(pipeline_, GST_STATE_NULL);
}

void GstSharedConsumer::check()
{
    auto* bus = gst_element_get_bus(pipeline_);
    auto* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    gst_object_unref(bus);
    if (message)
    {
        gst_message_unref(message);
        throw std::runtime_error("Shared content consumer failed");
    }
}
} // namespace rkrobot
