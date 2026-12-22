#pragma once
#include "speech_capture.hpp"
#include <gst/gst.h>
#include <memory>

namespace rkrobot
{
class SpeechBranchGate
{
  public:
    explicit SpeechBranchGate(std::shared_ptr<SpeechCapture>);
    ~SpeechBranchGate();
    void consume(GstBuffer*, GstPad*);
    void event(GstEventType);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Called before PLAYING. The pipeline owns callback references until destroyed.
void attach_speech_branch(GstElement*,
                          const std::shared_ptr<SpeechCapture>&);
} // namespace rkrobot
