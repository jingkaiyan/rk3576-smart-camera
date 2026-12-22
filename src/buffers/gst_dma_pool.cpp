#include "gst_dma_pool.hpp"
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>

namespace
{
struct PoolState
{
    int heap{open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC)};
    GstAllocator* allocator{gst_dmabuf_allocator_new()};
    GstVideoInfo info{};

    ~PoolState()
    {
        if (heap >= 0)
        {
            close(heap);
        }
        gst_object_unref(allocator);
    }
};

GQuark audit_key()
{
    return g_quark_from_static_string("rk-preview-dma-map-audit");
}

gpointer deny_map(GstMemory* memory, gsize, GstMapFlags)
{
    auto* audit = static_cast<std::shared_ptr<rkrobot::DmaPreviewAudit>*>(
        g_object_get_qdata(G_OBJECT(memory->allocator), audit_key()));
    ++(*audit)->cpu_map_attempts;
    return nullptr;
}

gpointer deny_map_full(GstMemory* memory, GstMapInfo* info, gsize size)
{
    return deny_map(memory, size, info->flags);
}
} // namespace

typedef struct _GstRkDmaPool
{
    GstBufferPool parent;
    PoolState* state;
} GstRkDmaPool;

typedef struct _GstRkDmaPoolClass
{
    GstBufferPoolClass parent;
} GstRkDmaPoolClass;
G_DEFINE_TYPE(GstRkDmaPool, gst_rk_dma_pool, GST_TYPE_BUFFER_POOL)

namespace
{
gboolean set_config(GstBufferPool* pool, GstStructure* config)
{
    GstCaps* caps = nullptr;
    guint size = 0, minimum = 0, maximum = 0;
    auto& state = *reinterpret_cast<GstRkDmaPool*>(pool)->state;
    if (!gst_buffer_pool_config_get_params(config, &caps, &size, &minimum, &maximum) || !caps
        || !gst_video_info_from_caps(&state.info, caps)
        || GST_VIDEO_INFO_FORMAT(&state.info) != GST_VIDEO_FORMAT_NV12
        || GST_VIDEO_INFO_WIDTH(&state.info) != 1280 || GST_VIDEO_INFO_HEIGHT(&state.info) != 720
        || size != GST_VIDEO_INFO_SIZE(&state.info) || state.heap < 0)
    {
        return FALSE;
    }
    return GST_BUFFER_POOL_CLASS(gst_rk_dma_pool_parent_class)->set_config(pool, config);
}

GstFlowReturn allocate_buffer(GstBufferPool* pool, GstBuffer** result, GstBufferPoolAcquireParams*)
{
    const auto& state = *reinterpret_cast<GstRkDmaPool*>(pool)->state;
    dma_heap_allocation_data allocation{};
    allocation.len = GST_VIDEO_INFO_SIZE(&state.info);
    allocation.fd_flags = O_RDWR | O_CLOEXEC;
    if (ioctl(state.heap, DMA_HEAP_IOCTL_ALLOC, &allocation))
    {
        return GST_FLOW_ERROR;
    }
    auto* memory = gst_dmabuf_allocator_alloc(state.allocator, allocation.fd, allocation.len);
    if (!memory)
    {
        close(allocation.fd);
        return GST_FLOW_ERROR;
    }
    auto* buffer = gst_buffer_new();
    gst_buffer_append_memory(buffer, memory);
    gsize offsets[GST_VIDEO_MAX_PLANES] = {0, 1280 * 720};
    gint strides[GST_VIDEO_MAX_PLANES] = {1280, 1280};
    auto* meta = gst_buffer_add_video_meta_full(
        buffer, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, 1280, 720, 2, offsets, strides);
    meta->meta.flags =
        static_cast<GstMetaFlags>(meta->meta.flags | GST_META_FLAG_POOLED | GST_META_FLAG_LOCKED);
    *result = buffer;
    return GST_FLOW_OK;
}

void finalize(GObject* object)
{
    delete reinterpret_cast<GstRkDmaPool*>(object)->state;
    G_OBJECT_CLASS(gst_rk_dma_pool_parent_class)->finalize(object);
}
} // namespace

static void gst_rk_dma_pool_class_init(GstRkDmaPoolClass* type)
{
    G_OBJECT_CLASS(type)->finalize = finalize;
    GST_BUFFER_POOL_CLASS(type)->set_config = set_config;
    GST_BUFFER_POOL_CLASS(type)->alloc_buffer = allocate_buffer;
}

static void gst_rk_dma_pool_init(GstRkDmaPool* self)
{
    self->state = new PoolState;
}

GstBufferPool* rkrobot::create_preview_dma_pool(std::shared_ptr<DmaPreviewAudit> audit)
{
    auto* pool = reinterpret_cast<GstRkDmaPool*>(g_object_new(gst_rk_dma_pool_get_type(), nullptr));
    if (pool->state->heap < 0)
    {
        gst_object_unref(pool);
        return nullptr;
    }
    auto* allocator = pool->state->allocator;
    g_object_set_qdata_full(G_OBJECT(allocator),
                            audit_key(),
                            new std::shared_ptr<DmaPreviewAudit>(std::move(audit)),
                            [](gpointer value)
                            {
                                delete static_cast<std::shared_ptr<DmaPreviewAudit>*>(value);
                            });
    allocator->mem_map = deny_map;
    allocator->mem_map_full = deny_map_full;
    return GST_BUFFER_POOL(pool);
}
