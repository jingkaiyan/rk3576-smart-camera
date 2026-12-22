#pragma once
#include <gst/gst.h>
#include <memory>

namespace rkrobot
{
class SharedVideoSource;

// Headless diagnostic consumer. No camera, microphone or playback device.
class GstSharedConsumer
{
  public:
    GstSharedConsumer();
    ~GstSharedConsumer();
    GstSharedConsumer(const GstSharedConsumer&) = delete;
    GstSharedConsumer& operator=(const GstSharedConsumer&) = delete;

    GstElement* get() const
    {
        return pipeline_;
    }

    void start(const std::shared_ptr<SharedVideoSource>& source);
    void stop();
    void check();

  private:
    GstElement* pipeline_{};
    bool started_{false};
};
} // namespace rkrobot
