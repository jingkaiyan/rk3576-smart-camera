#pragma once
#include <gst/gst.h>
#include <memory>
#include <string>

namespace rkrobot
{
// One producer per abstract Unix socket. Each reader has independent credits.
class EncodedPool
{
  public:
    explicit EncodedPool(const std::string& name);
    ~EncodedPool();
    bool needs_keyframe() const noexcept;
    void publish(GstBuffer* au, bool hevc, GstClockTime origin=0) noexcept;

  private:
    struct State;
    std::unique_ptr<State> state;
};

class EncodedReader
{
  public:
    EncodedReader(const std::string& name, bool hevc);
    ~EncodedReader();
    // Returns an owned copy so downstream cannot retain a shared slot.
    GstBuffer* next(int timeout_ms);

  private:
    struct State;
    std::unique_ptr<State> state;
};

// The pipeline owns the subscription. Set it to NULL before unref.
void subscribe_encoded_pool(GstElement* pipeline, const std::string& name, bool hevc);
} // namespace rkrobot
