#pragma once
#include <gst/gst.h>
#include <cstdint>
#include <memory>

namespace rkrobot
{
struct QueueObservation
{
    std::uint64_t input{}, output{}, overruns{};
    unsigned pending{};
};

// Control-owner API; detach after streaming stops. Never retains/maps buffers.
class GstQueueObserver
{
  public:
    GstQueueObserver();
    ~GstQueueObserver();
    GstQueueObserver(const GstQueueObserver&) = delete;
    GstQueueObserver& operator=(const GstQueueObserver&) = delete;
    void attach(GstElement* queue);
    void detach();
    QueueObservation snapshot() const;

  private:
    struct State;
    std::shared_ptr<State> state_;
    GstElement* queue_{};
    GstPad* input_{};
    GstPad* output_{};
    gulong input_probe_{}, output_probe_{}, signal_{};
    QueueObservation final_;
};
} // namespace rkrobot
