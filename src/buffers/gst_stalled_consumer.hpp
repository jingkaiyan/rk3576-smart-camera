#pragma once
#include "shared_video_source.hpp"
#include <gst/gst.h>
#include <memory>
#include <stdexcept>
#include <string>

namespace rkrobot
{
// Diagnostic subscriber: deliberately never drains its single-buffer sinks.
class GstStalledConsumer
{
  public:
    GstStalledConsumer() = default;
    GstStalledConsumer(const GstStalledConsumer&) = delete;
    GstStalledConsumer& operator=(const GstStalledConsumer&) = delete;

    ~GstStalledConsumer()
    {
        if (pipeline_)
        {
            gst_element_set_state(pipeline_, GST_STATE_NULL);
            gst_object_unref(pipeline_);
        }
    }

    void start(const std::shared_ptr<SharedVideoSource>& source)
    {
        if (pipeline_)
        {
            throw std::logic_error("Stalled consumer already started");
        }
        GError* error = nullptr;
        pipeline_ = gst_parse_launch(
            "appsrc name=camera ! appsink sync=false async=false max-buffers=1 drop=false "
            "enable-last-sample=false wait-on-eos=false "
            "appsrc name=microphone ! appsink sync=false async=false max-buffers=1 drop=false "
            "enable-last-sample=false wait-on-eos=false",
            &error);
        const bool valid = pipeline_ && !error;
        g_clear_error(&error);
        if (!valid)
        {
            throw std::runtime_error("Stalled consumer graph unavailable");
        }
        source->attach(pipeline_);
        source->attach_audio(pipeline_);
        if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            throw std::runtime_error("Stalled consumer could not start");
        }
    }

    void check_bounds() const
    {
        for (const auto* name : {"camera", "microphone"})
        {
            auto* input = gst_bin_get_by_name(GST_BIN(pipeline_), name);
            guint64 queued = 0;
            g_object_get(input, "current-level-buffers", &queued, nullptr);
            gst_object_unref(input);
            if (!queued || queued > (std::string(name) == "camera" ? 2u : 32u))
            {
                throw std::runtime_error("Stalled consumer backlog invalid: " + std::string(name)
                                         + "=" + std::to_string(queued));
            }
        }
    }

  private:
    GstElement* pipeline_{};
};
} // namespace rkrobot
