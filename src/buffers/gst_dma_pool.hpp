#pragma once
#include <gst/gst.h>
#include <atomic>
#include <memory>

namespace rkrobot
{
struct DmaPreviewAudit
{
    std::atomic<guint64> cpu_map_attempts{0};
    std::atomic<guint64> hardware_frames{0};
    std::atomic<guint64> rga_total_us{0};
};

// Linear NV12 DMA-heap buffers. CPU mappings are denied, including implicit
// GL-upload fallbacks. The audit remains alive as long as any memory survives.
GstBufferPool* create_preview_dma_pool(std::shared_ptr<DmaPreviewAudit> audit);
} // namespace rkrobot
