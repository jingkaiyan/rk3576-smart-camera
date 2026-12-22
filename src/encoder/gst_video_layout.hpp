#pragma once
#include <gst/video/video.h>
#include <algorithm>

namespace rkrobot
{
// COPY_META may skip memory-tagged VideoMeta on a newly wrapped DMA memory.
// Keep the allocator's real padding/offsets instead of inferring a tight layout.
inline bool preserve_video_layout(GstBuffer* output, const GstVideoMeta& source)
{
    if (auto* present = gst_buffer_get_video_meta(output))
    {
        if (present->format != source.format || present->width != source.width
            || present->height != source.height || present->n_planes != source.n_planes)
        {
            return false;
        }
        for (unsigned i = 0; i < source.n_planes; ++i)
        {
            if (present->offset[i] != source.offset[i] || present->stride[i] != source.stride[i])
            {
                return false;
            }
        }
        return true;
    }
    gsize offsets[GST_VIDEO_MAX_PLANES]{};
    gint strides[GST_VIDEO_MAX_PLANES]{};
    std::copy_n(source.offset, GST_VIDEO_MAX_PLANES, offsets);
    std::copy_n(source.stride, GST_VIDEO_MAX_PLANES, strides);
    return gst_buffer_add_video_meta_full(output,
                                          source.flags,
                                          source.format,
                                          source.width,
                                          source.height,
                                          source.n_planes,
                                          offsets,
                                          strides)
           != nullptr;
}
} // namespace rkrobot
