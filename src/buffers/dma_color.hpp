#pragma once
#include <gst/video/video.h>
#include <memory>

namespace rkrobot
{
// The source lease must remain live until process returns. The caller owns
// the RGB fd and its mapping for this object's lifetime (one per RKNN slot).
class DmaColor
{
  public:
    explicit DmaColor(int rgb_fd = -1);
    ~DmaColor();
    DmaColor(const DmaColor&) = delete;
    DmaColor& operator=(const DmaColor&) = delete;
    bool process(GstBuffer*, const GstVideoInfo&);
    // For snapshots only. The returned GstBuffer owns a duplicate fd.
    GstBuffer* jpeg_input() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
} // namespace rkrobot
