#include "gst_preview_resize.hpp"
#include "gst_dma_pool.hpp"
#include <gst/base/gstbasetransform.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <mutex>
#if RKROBOT_HAS_RGA
#include <im2d.hpp>
#endif

namespace
{
struct ResizeState
{
    GstVideoInfo input{}, output{};
    std::shared_ptr<rkrobot::DmaPreviewAudit> audit{std::make_shared<rkrobot::DmaPreviewAudit>()};
};

constexpr const char* input_caps =
    "video/x-raw,format=NV12,width=(int)[1280,3840],height=(int)[720,2160],pixel-aspect-ratio=1/"
    "1,interlace-mode=progressive";
constexpr const char* output_caps =
    "video/x-raw,format=NV12,width=1280,height=720,pixel-aspect-ratio=1/"
    "1,interlace-mode=progressive";

enum
{
    PropertyNone,
    PropertyHardwareFrames,
    PropertyCpuMaps,
    PropertyRgaTime
};
} // namespace

typedef struct _GstRkPreviewResize
{
    GstBaseTransform parent;
    ResizeState* state;
} GstRkPreviewResize;

typedef struct _GstRkPreviewResizeClass
{
    GstBaseTransformClass parent;
} GstRkPreviewResizeClass;
G_DEFINE_TYPE(GstRkPreviewResize, gst_rk_preview_resize, GST_TYPE_BASE_TRANSFORM)

namespace
{
GstCaps*
transform_caps(GstBaseTransform*, GstPadDirection direction, GstCaps* caps, GstCaps* filter)
{
    auto* result = gst_caps_copy(caps);
    for (guint i = 0; i < gst_caps_get_size(result); ++i)
    {
        auto* structure = gst_caps_get_structure(result, i);
        if (direction == GST_PAD_SINK)
        {
            gst_structure_set(
                structure, "width", G_TYPE_INT, 1280, "height", G_TYPE_INT, 720, nullptr);
        }
        else
        {
            gst_structure_set(structure,
                              "width",
                              GST_TYPE_INT_RANGE,
                              1280,
                              3840,
                              "height",
                              GST_TYPE_INT_RANGE,
                              720,
                              2160,
                              nullptr);
        }
    }
    if (filter)
    {
        auto* intersection = gst_caps_intersect_full(filter, result, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(result);
        result = intersection;
    }
    return result;
}

gboolean set_caps(GstBaseTransform* transform, GstCaps* input, GstCaps* output)
{
    auto& state = *reinterpret_cast<GstRkPreviewResize*>(transform)->state;
    if (!gst_video_info_from_caps(&state.input, input)
        || !gst_video_info_from_caps(&state.output, output))
    {
        return FALSE;
    }
    const int width = GST_VIDEO_INFO_WIDTH(&state.input),
              height = GST_VIDEO_INFO_HEIGHT(&state.input);
    return GST_VIDEO_INFO_FORMAT(&state.input) == GST_VIDEO_FORMAT_NV12
           && GST_VIDEO_INFO_FORMAT(&state.output) == GST_VIDEO_FORMAT_NV12 && width >= 1280
           && width <= 3840 && width % 16 == 0 && height >= 720 && height <= 2160 && height % 2 == 0
           && width * 9 == height * 16 && GST_VIDEO_INFO_WIDTH(&state.output) == 1280
           && GST_VIDEO_INFO_HEIGHT(&state.output) == 720;
}

gboolean
transform_size(GstBaseTransform*, GstPadDirection, GstCaps*, gsize, GstCaps* other, gsize* size)
{
    GstVideoInfo info{};
    if (!gst_video_info_from_caps(&info, other))
    {
        return FALSE;
    }
    *size = GST_VIDEO_INFO_SIZE(&info);
    return TRUE;
}

gboolean decide_allocation(GstBaseTransform* transform, GstQuery* query)
{
    auto& state = *reinterpret_cast<GstRkPreviewResize*>(transform)->state;
    GstCaps* caps = nullptr;
    gst_query_parse_allocation(query, &caps, nullptr);
    if (!caps)
    {
        return FALSE;
    }
    while (gst_query_get_n_allocation_pools(query))
    {
        gst_query_remove_nth_allocation_pool(query, 0);
    }
    auto* pool = rkrobot::create_preview_dma_pool(state.audit);
    if (!pool)
    {
        return FALSE;
    }
    auto* config = gst_buffer_pool_get_config(pool);
    const auto size = GST_VIDEO_INFO_SIZE(&state.output);
    gst_buffer_pool_config_set_params(config, caps, size, 4, 12);
    if (!gst_buffer_pool_set_config(pool, config))
    {
        gst_object_unref(pool);
        return FALSE;
    }
    gst_query_add_allocation_pool(query, pool, size, 4, 12);
    gst_object_unref(pool);
    return GST_BASE_TRANSFORM_CLASS(gst_rk_preview_resize_parent_class)
        ->decide_allocation(transform, query);
}

#if RKROBOT_HAS_RGA
struct DmaView
{
    int fd, pitch, height_stride;
};

bool dma_view(GstBuffer* buffer, int width, int height, DmaView& view)
{
    if (gst_buffer_n_memory(buffer) != 1)
    {
        return false;
    }
    auto* memory = gst_buffer_peek_memory(buffer, 0);
    auto* meta = gst_buffer_get_video_meta(buffer);
    gsize offset = 0, maximum = 0;
    const auto size = gst_memory_get_sizes(memory, &offset, &maximum);
    if (!gst_is_dmabuf_memory(memory) || offset || !meta || meta->format != GST_VIDEO_FORMAT_NV12
        || meta->width != static_cast<unsigned>(width)
        || meta->height != static_cast<unsigned>(height) || meta->n_planes != 2 || meta->offset[0]
        || meta->stride[0] < width || meta->stride[0] % 16 || meta->stride[1] != meta->stride[0]
        || meta->offset[1] % meta->stride[0])
    {
        return false;
    }
    const auto hstride = meta->offset[1] / meta->stride[0];
    if (hstride < static_cast<unsigned>(height) || hstride > 4096 || hstride % 2
        || meta->offset[1] > size
        || static_cast<gsize>(meta->stride[1]) * height / 2 > size - meta->offset[1])
    {
        return false;
    }
    view = {gst_dmabuf_memory_get_fd(memory), meta->stride[0], static_cast<int>(hstride)};
    return view.fd >= 0;
}

#endif

GstFlowReturn transform(GstBaseTransform* transform, GstBuffer* input, GstBuffer* output)
{
#if RKROBOT_HAS_RGA
    auto& state = *reinterpret_cast<GstRkPreviewResize*>(transform)->state;
    const int width = GST_VIDEO_INFO_WIDTH(&state.input),
              height = GST_VIDEO_INFO_HEIGHT(&state.input);
    DmaView source{}, target{};
    if (!dma_view(input, width, height, source) || !dma_view(output, 1280, 720, target))
    {
        GST_ELEMENT_ERROR(transform,
                          RESOURCE,
                          FAILED,
                          ("RGA requires validated single-FD NV12 DMA buffers"),
                          ("No CPU packing fallback"));
        return GST_FLOW_ERROR;
    }
    auto src = wrapbuffer_fd_t(
        source.fd, width, height, source.pitch, source.height_stride, RK_FORMAT_YCbCr_420_SP);
    auto dst = wrapbuffer_fd_t(
        target.fd, 1280, 720, target.pitch, target.height_stride, RK_FORMAT_YCbCr_420_SP);
    // Synchronous hardware completion precedes source lease release and GPU import.
    const auto started = g_get_monotonic_time();
    const auto status = imresize(src, dst);
    state.audit->rga_total_us += g_get_monotonic_time() - started;
    if (status != IM_STATUS_SUCCESS)
    {
        GST_ELEMENT_ERROR(transform,
                          RESOURCE,
                          FAILED,
                          ("DMA FD-to-FD RGA resize failed"),
                          ("status=%d", static_cast<int>(status)));
        return GST_FLOW_ERROR;
    }
    ++state.audit->hardware_frames;
    return GST_FLOW_OK;
#else
    (void)transform;
    (void)input;
    (void)output;
    return GST_FLOW_NOT_SUPPORTED;
#endif
}

gboolean transform_meta(GstBaseTransform* self, GstBuffer* output, GstMeta* meta, GstBuffer* input)
{
    // Never copy input geometry/strides onto the smaller output allocation.
    if (meta->info->api == GST_VIDEO_META_API_TYPE)
    {
        return FALSE;
    }
    return GST_BASE_TRANSFORM_CLASS(gst_rk_preview_resize_parent_class)
        ->transform_meta(self, output, meta, input);
}

void get_property(GObject* object, guint property, GValue* value, GParamSpec*)
{
    const auto& audit = reinterpret_cast<GstRkPreviewResize*>(object)->state->audit;
    if (property == PropertyRgaTime)
    {
        g_value_set_uint64(value, audit->rga_total_us);
    }
    else if (property == PropertyHardwareFrames)
    {
        g_value_set_uint64(value, audit->hardware_frames);
    }
    else if (property == PropertyCpuMaps)
    {
        g_value_set_uint64(value, audit->cpu_map_attempts);
    }
}

void finalize(GObject* object)
{
    delete reinterpret_cast<GstRkPreviewResize*>(object)->state;
    G_OBJECT_CLASS(gst_rk_preview_resize_parent_class)->finalize(object);
}
} // namespace

static void gst_rk_preview_resize_class_init(GstRkPreviewResizeClass* type)
{
    auto* object = G_OBJECT_CLASS(type);
    object->finalize = finalize;
    object->get_property = get_property;
    g_object_class_install_property(object,
                                    PropertyHardwareFrames,
                                    g_param_spec_uint64("dma-frames",
                                                        "DMA frames",
                                                        "Completed FD-to-FD RGA jobs",
                                                        0,
                                                        G_MAXUINT64,
                                                        0,
                                                        G_PARAM_READABLE));
    g_object_class_install_property(
        object,
        PropertyCpuMaps,
        g_param_spec_uint64("cpu-map-attempts",
                            "CPU maps",
                            "Denied preview output CPU mapping attempts",
                            0,
                            G_MAXUINT64,
                            0,
                            G_PARAM_READABLE));
    g_object_class_install_property(object,
                                    PropertyRgaTime,
                                    g_param_spec_uint64("rga-total-us",
                                                        "RGA time",
                                                        "Accumulated synchronous RGA job time",
                                                        0,
                                                        G_MAXUINT64,
                                                        0,
                                                        G_PARAM_READABLE));
    auto* element = GST_ELEMENT_CLASS(type);
    gst_element_class_set_static_metadata(element,
                                          "DMA RGA preview resize",
                                          "Filter/Video",
                                          "Single-FD NV12 RGA resize; no CPU pixel copy",
                                          "RK3576 project");
    auto* sink_caps = gst_caps_from_string(input_caps);
    auto* src_caps = gst_caps_from_string(output_caps);
    gst_element_class_add_pad_template(
        element, gst_pad_template_new("sink", GST_PAD_SINK, GST_PAD_ALWAYS, sink_caps));
    gst_element_class_add_pad_template(
        element, gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, src_caps));
    gst_caps_unref(sink_caps);
    gst_caps_unref(src_caps);
    auto* base = GST_BASE_TRANSFORM_CLASS(type);
    base->transform_caps = transform_caps;
    base->set_caps = set_caps;
    base->transform_size = transform_size;
    base->decide_allocation = decide_allocation;
    base->transform = transform;
    base->transform_meta = transform_meta;
}

static void gst_rk_preview_resize_init(GstRkPreviewResize* self)
{
    self->state = new ResizeState;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), FALSE);
}

bool rkrobot::register_preview_resize()
{
#if RKROBOT_HAS_RGA
    static std::once_flag once;
    static bool registered = false;
    std::call_once(once,
                   []
                   {
                       registered = gst_element_register(nullptr,
                                                         "rkpreviewresize",
                                                         GST_RANK_NONE,
                                                         gst_rk_preview_resize_get_type());
                   });
    return registered;
#else
    return false;
#endif
}
