#include "thread_policy.hpp"
#include <linux/media-bus-format.h>
#include "gst_dma_camera.hpp"
#include "capture_sequence.hpp"
#include "capture_gap_trace.hpp"
#include "camera_capture.hpp"
#include <gst/base/gstpushsrc.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <linux/videodev2.h>
#include <linux/v4l2-subdev.h>
#include <sys/ioctl.h>
#include <cmath>
#include <fcntl.h>
#include <unistd.h>
#include <atomic>
#include <utility>
#include <mutex>

namespace
{
struct CameraState
{
    std::mutex mutex;
    std::shared_ptr<rkvision::CameraSession> camera;
    std::atomic<bool> cancelled{false};
    std::atomic<guint64> pool_size{0}, leased_peak{0}, dequeue_wait_max_us{0};
    std::atomic<guint64> sequence_gaps{0}, frames{0}, dequeue_wait_us{0};
    guint32 previous_sequence{};
    gint64 previous_timestamp_us{};
    unsigned sequence_events{};
    rkrobot::CaptureGapTrace gap_trace;
    GstAllocator* allocator{gst_dmabuf_allocator_new()};
    bool read_only_consumers = false;
    bool explicit_pool = false;
    guint width{1920}, height{1080}, fps{60}, requested_buffers{8};
    std::string device{"/dev/video51"};
    GstVideoInfo info{};

    ~CameraState()
    {
        gst_object_unref(allocator);
    }

    std::shared_ptr<rkvision::CameraSession> acquire()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return camera;
    }
};

enum
{
    PropertyNone,
    PropertyDevice,
    PropertyWidth,
    PropertyHeight,
    PropertyFrameRate,
    PropertyRequestedBuffers,
    PropertyPoolSize,
    PropertyLeasedPeak,
    PropertyWaitMax,
    PropertySequenceGaps,
    PropertyFrames,
    PropertyWaitTotal
};
} // namespace

typedef struct _GstRkDmaCamera
{
    GstPushSrc parent;
    CameraState* state;
} GstRkDmaCamera;

typedef struct _GstRkDmaCameraClass
{
    GstPushSrcClass parent;
} GstRkDmaCameraClass;
G_DEFINE_TYPE(GstRkDmaCamera, gst_rk_dma_camera, GST_TYPE_PUSH_SRC)

namespace
{
void set_property(GObject* object, guint property, const GValue* value, GParamSpec*)
{
    auto& state = *reinterpret_cast<GstRkDmaCamera*>(object)->state;
    if (property == PropertyRequestedBuffers)
    {
        state.requested_buffers = g_value_get_uint(value);
        state.explicit_pool = true;
    }
    else if (property == PropertyWidth)
    {
        state.width = g_value_get_uint(value);
    }
    else if (property == PropertyHeight)
    {
        state.height = g_value_get_uint(value);
    }
    else if (property == PropertyFrameRate)
    {
        state.fps = g_value_get_uint(value);
    }
    else if (property == PropertyDevice)
    {
        const auto* text = g_value_get_string(value);
        state.device = text ? text : "";
    }
}

void get_property(GObject* object, guint property, GValue* value, GParamSpec*)
{
    const auto& state = *reinterpret_cast<GstRkDmaCamera*>(object)->state;
    if (property == PropertyRequestedBuffers)
    {
        g_value_set_uint(value, state.requested_buffers);
        return;
    }
    if (property == PropertySequenceGaps)
    {
        g_value_set_uint64(value, state.sequence_gaps.load());
    }
    else if (property == PropertyFrames)
    {
        g_value_set_uint64(value, state.frames.load());
    }
    else if (property == PropertyWaitTotal)
    {
        g_value_set_uint64(value, state.dequeue_wait_us.load());
    }
    else if (property == PropertyPoolSize)
    {
        g_value_set_uint64(value, state.pool_size.load());
    }
    else if (property == PropertyLeasedPeak)
    {
        g_value_set_uint64(value, state.leased_peak.load());
    }
    else if (property == PropertyWaitMax)
    {
        g_value_set_uint64(value, state.dequeue_wait_max_us.load());
    }
    else if (property == PropertyWidth)
    {
        g_value_set_uint(value, state.width);
    }
    else if (property == PropertyHeight)
    {
        g_value_set_uint(value, state.height);
    }
    else if (property == PropertyFrameRate)
    {
        g_value_set_uint(value, state.fps);
    }
    else if (property == PropertyDevice)
    {
        g_value_set_string(value, state.device.c_str());
    }
}

GstCaps* get_caps(GstBaseSrc* source, GstCaps* filter)
{
    const auto& state = *reinterpret_cast<GstRkDmaCamera*>(source)->state;
    auto* caps = gst_caps_new_simple("video/x-raw",
                                     "format",
                                     G_TYPE_STRING,
                                     "NV12",
                                     "width",
                                     G_TYPE_INT,
                                     static_cast<int>(state.width),
                                     "height",
                                     G_TYPE_INT,
                                     static_cast<int>(state.height),
                                     "framerate",
                                     GST_TYPE_FRACTION,
                                     static_cast<int>(state.fps),
                                     1,
                                     "pixel-aspect-ratio",
                                     GST_TYPE_FRACTION,
                                     1,
                                     1,
                                     "interlace-mode",
                                     G_TYPE_STRING,
                                     "progressive",
                                     "colorimetry",
                                     G_TYPE_STRING,
                                     "1:3:5:1",
                                     nullptr);
    if (filter)
    {
        auto* intersection = gst_caps_intersect_full(filter, caps, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(caps);
        caps = intersection;
    }
    return caps;
}

gboolean start(GstBaseSrc* source)
{
    auto& state = *reinterpret_cast<GstRkDmaCamera*>(source)->state;
    try
    {
        const bool main = state.device == "/dev/video51" && state.width >= 1280;
        const bool aux = state.device == "/dev/video52" && (state.width == 640 || state.width == 1280 || state.width == 1920);
        if ((!main && !aux) || state.width % 16
            || state.width * 9 != state.height * 16)
        {
            throw std::runtime_error("DMA camera requires the validated node and 16:9 geometry");
        }
        if (state.fps > 60)
        {
            throw std::runtime_error("IMX415 camera profiles support at most 60fps");
        }
        const int sensor = open("/dev/v4l-subdev9", O_RDONLY | O_CLOEXEC);
        v4l2_subdev_format sensor_format{};
        sensor_format.which = V4L2_SUBDEV_FORMAT_ACTIVE;
        const bool queried = sensor >= 0 && ioctl(sensor, VIDIOC_SUBDEV_G_FMT, &sensor_format) == 0;
        const auto& fmt = sensor_format.format;
        const bool raw10 = queried && fmt.code == MEDIA_BUS_FMT_SGBRG10_1X10;
        const bool binned = queried && fmt.code == MEDIA_BUS_FMT_SGBRG12_1X12
                            && fmt.width == 1944 && fmt.height == 1097
                            && state.width <= 1920 && state.height <= 1080;
        if (sensor >= 0)
        {
            close(sensor);
        }
        if (!raw10 && !binned)
        {
            throw std::runtime_error("Expected IMX415 RAW10 or FHD binned RAW12");
        }
        rkvision::CaptureConfig config;
        config.device = state.device;
        config.width = state.width;
        config.height = state.height;
        config.fourcc = V4L2_PIX_FMT_NV12;
        config.api = rkvision::BufferApi::MultiPlanar;
        config.export_dmabuf = true;
        // GStreamer consumers import the FD; no persistent CPU VMA is needed.
        config.map_cpu = false;
        state.read_only_consumers = g_strcmp0(g_getenv("RKROBOT_CAMERA_READ_ONLY"), "1") == 0;
        config.read_only_consumers = state.read_only_consumers;
        // 4K capture feeds both DRM and the hardware encoder. Keep enough
        // queued buffers while these consumers hold their DMA-BUF leases.
        config.buffers = state.requested_buffers;
        if (state.width == 3840 && !state.explicit_pool)
        {
            config.buffers = rkvision::kMaxCaptureBuffers;
            const auto* audit = g_getenv("RKROBOT_4K_BUFFER_AUDIT");
            if (g_strcmp0(audit, "8") == 0)
                config.buffers = 8;
            else if (g_strcmp0(audit, "10") == 0)
                config.buffers = 10;
        }
        // Reboots reset V4L2 labels to DEFAULT on this BSP. Request the
        // existing project NV12 colour contract, then verify driver readback.
        config.color_metadata = rkvision::CaptureColorMetadata{V4L2_COLORSPACE_SRGB,
                                                               V4L2_XFER_FUNC_709,
                                                               V4L2_YCBCR_ENC_709,
                                                               V4L2_QUANTIZATION_FULL_RANGE};
        auto camera = rkvision::CameraSession::start(config);
        if (state.explicit_pool && camera->pool_stats().buffers != config.buffers)
            throw std::runtime_error("V4L2 pool differs from negotiated IPC capacity");
        g_printerr("event=capture_cache_policy read_only=%d recycle_clean=%s finish_invalidate=kept\n",
                   state.read_only_consumers, state.read_only_consumers ? "skip" : "sync");
        const auto& format = camera->device().current;
        gst_video_info_set_format(&state.info, GST_VIDEO_FORMAT_NV12, state.width, state.height);
        if (format.fourcc != V4L2_PIX_FMT_NV12 || format.width != state.width
            || format.height != state.height || format.field != V4L2_FIELD_NONE
            || format.strides.size() != 1 || format.strides[0] != state.width
            || format.image_sizes.size() != 1
            || format.image_sizes[0] < GST_VIDEO_INFO_SIZE(&state.info)
            || format.colorspace != V4L2_COLORSPACE_SRGB
            || format.transfer_function != V4L2_XFER_FUNC_709
            || format.ycbcr_encoding != V4L2_YCBCR_ENC_709
            || format.quantization != V4L2_QUANTIZATION_FULL_RANGE)
        {
            throw std::runtime_error("Unexpected single-FD NV12 layout/color metadata");
        }
        std::lock_guard<std::mutex> lock(state.mutex);
        state.pool_size = state.leased_peak = state.dequeue_wait_max_us = 0;
        state.sequence_gaps = state.frames = state.dequeue_wait_us = 0;
        state.previous_sequence = 0;
        state.previous_timestamp_us = 0;
        state.sequence_events = 0;
        state.gap_trace.reset();
        if (const auto* name = g_getenv("RKROBOT_CAPTURE_GAP_TRACE_INSTANCE"))
        {
            const std::string instance(name);
            if (instance.rfind("rk3576-gap-", 0) != 0
                || instance.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")
                       != std::string::npos)
                throw std::runtime_error("Expected a private rk3576-gap trace instance name");
            state.gap_trace.arm("/sys/kernel/tracing/instances/" + instance);
        }
        state.cancelled = false;
        state.camera = std::move(camera);
        return TRUE;
    }
    catch (const std::exception& error)
    {
        GST_ELEMENT_ERROR(
            source, RESOURCE, OPEN_READ, ("DMA camera start failed"), ("%s", error.what()));
        return FALSE;
    }
}

gboolean unlock(GstBaseSrc* source)
{
    auto& state = *reinterpret_cast<GstRkDmaCamera*>(source)->state;
    state.cancelled = true;
    if (auto camera = state.acquire())
    {
        camera->stop();
    }
    return TRUE;
}

gboolean stop(GstBaseSrc* source)
{
    unlock(source);
    auto& state = *reinterpret_cast<GstRkDmaCamera*>(source)->state;
    std::lock_guard<std::mutex> lock(state.mutex);
    state.camera.reset();
    state.gap_trace.reset();
    return TRUE;
}

GstFlowReturn create(GstPushSrc* source, GstBuffer** output)
{
    rkrobot::threads::apply(rkrobot::threads::Role::Capture);
    auto& state = *reinterpret_cast<GstRkDmaCamera*>(source)->state;
    try
    {
        const auto camera = state.acquire();
        if (!camera)
        {
            return GST_FLOW_FLUSHING;
        }
        while (!state.cancelled)
        {
            const auto began = g_get_monotonic_time();
            auto frame = camera->next(1000);
            const auto waited = guint64(g_get_monotonic_time() - began);
            auto old_wait = state.dequeue_wait_max_us.load();
            while (old_wait < waited
                   && !state.dequeue_wait_max_us.compare_exchange_weak(old_wait, waited))
            {
            }
            state.dequeue_wait_us += waited;
            const auto sequence = frame.info().sequence;
            const auto delta = sequence - state.previous_sequence;
            if (state.frames++ && delta != 1)
            {
                const auto step = rkrobot::compare_capture_sequence(state.previous_sequence, sequence);
                state.sequence_gaps += step.missing;
                if (step.kind == rkrobot::SequenceKind::Gap)
                {
                    try
                    {
                        if (state.gap_trace.freeze(state.previous_sequence, sequence,
                                                   frame.info().timestamp_us))
                            g_printerr("event=capture_gap_trace_frozen previous=%u current=%u\n",
                                       state.previous_sequence, sequence);
                    }
                    catch (const std::exception& error)
                    {
                        // A diagnostic failure must not stop camera delivery.
                        g_printerr("event=capture_gap_trace_error detail=%s\n", error.what());
                    }
                }
                if (state.sequence_events++ < 32)
                    g_printerr("event=capture_sequence previous=%u current=%u delta=%u "
                               "timestamp_delta_us=%lld dequeue_wait_us=%llu\n",
                               state.previous_sequence, sequence, delta,
                               static_cast<long long>(frame.info().timestamp_us - state.previous_timestamp_us),
                               static_cast<unsigned long long>(waited));
            }
            state.previous_sequence = sequence;
            state.previous_timestamp_us = frame.info().timestamp_us;
            const auto pool = camera->pool_stats();
            state.pool_size = pool.buffers;
            state.leased_peak = pool.peak_leased;
            const auto& planes = frame.planes();
            if (frame.info().timestamp_us <= 0 || planes.size() != 1 || planes[0].dma_fd < 0
                || planes[0].data_offset || planes[0].bytes < GST_VIDEO_INFO_SIZE(&state.info)
                || (frame.info().flags & V4L2_BUF_FLAG_ERROR)
                || (frame.info().flags & V4L2_BUF_FLAG_TIMESTAMP_MASK)
                       != V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC)
            {
                throw std::runtime_error("Invalid camera DMA frame or timestamp domain");
            }
            const auto timestamp =
                static_cast<GstClockTime>(frame.info().timestamp_us) * GST_USECOND;
            const auto base = gst_element_get_base_time(GST_ELEMENT(source));
            if (timestamp < base)
            {
                continue; // Discard buffers captured before PLAYING.
            }
            const int fd = fcntl(planes[0].dma_fd, F_DUPFD_CLOEXEC, 0);
            if (fd < 0)
            {
                throw std::runtime_error("Cannot retain camera DMA FD");
            }
            auto* memory =
                gst_dmabuf_allocator_alloc(state.allocator, fd, GST_VIDEO_INFO_SIZE(&state.info));
            if (!memory)
            {
                close(fd);
                throw std::runtime_error("Cannot wrap camera DMA FD");
            }
            if (state.read_only_consumers)
                GST_MINI_OBJECT_FLAG_SET(memory, GST_MEMORY_FLAG_READONLY);
            // Attach the lease to MEMORY, not the buffer container. Buffer copies
            // share this memory and must not allow an early QBUF/overwrite.
            auto* lease = new rkvision::Frame(std::move(frame));
            gst_mini_object_set_qdata(GST_MINI_OBJECT(memory),
                                      g_quark_from_static_string("rk-camera-lease"),
                                      lease,
                                      [](gpointer value)
                                      {
                                          delete static_cast<rkvision::Frame*>(value);
                                      });
            auto* buffer = gst_buffer_new();
            gst_buffer_append_memory(buffer, memory);
            gsize offsets[GST_VIDEO_MAX_PLANES] = {0, state.width * state.height};
            gint strides[GST_VIDEO_MAX_PLANES] = {static_cast<int>(state.width),
                                                  static_cast<int>(state.width)};
            gst_buffer_add_video_meta_full(buffer,
                                           GST_VIDEO_FRAME_FLAG_NONE,
                                           GST_VIDEO_FORMAT_NV12,
                                           state.width,
                                           state.height,
                                           2,
                                           offsets,
                                           strides);
            GST_BUFFER_PTS(buffer) = timestamp - base;
            GST_BUFFER_DURATION(buffer) = GST_SECOND / state.fps;
            GST_BUFFER_OFFSET(buffer) = lease->info().sequence;
            GST_BUFFER_OFFSET_END(buffer) = lease->info().sequence + 1;
            *output = buffer;
            return GST_FLOW_OK;
        }
        return GST_FLOW_FLUSHING;
    }
    catch (const rkvision::CaptureCancelled&)
    {
        return GST_FLOW_FLUSHING;
    }
    catch (const std::exception& error)
    {
        GST_ELEMENT_ERROR(
            source, RESOURCE, READ, ("DMA camera capture failed"), ("%s", error.what()));
        return GST_FLOW_ERROR;
    }
}

void finalize(GObject* object)
{
    delete reinterpret_cast<GstRkDmaCamera*>(object)->state;
    G_OBJECT_CLASS(gst_rk_dma_camera_parent_class)->finalize(object);
}
} // namespace

static void gst_rk_dma_camera_class_init(GstRkDmaCameraClass* type)
{
    auto* object = G_OBJECT_CLASS(type);

    object->set_property = set_property;
    object->get_property = get_property;
    const std::pair<guint, const char*> counters[] = {{PropertySequenceGaps, "sequence-gaps"},
                                                      {PropertyFrames, "capture-frames"},
                                                      {PropertyWaitTotal, "dequeue-wait-us"}};
    for (const auto& item : counters)
    {
        g_object_class_install_property(
            object,
            item.first,
            g_param_spec_uint64(
                item.second, item.second, item.second, 0, G_MAXUINT64, 0, G_PARAM_READABLE));
    }

    object->finalize = finalize;
    g_object_class_install_property(
        object,
        PropertyDevice,
        g_param_spec_string(
            "device", "Device", "Validated camera", "/dev/video51", G_PARAM_READWRITE));
    g_object_class_install_property(
        object,
        PropertyWidth,
        g_param_spec_uint("width", "Width", "Capture width", 640, 3840, 1920, G_PARAM_READWRITE));
    g_object_class_install_property(
        object,
        PropertyHeight,
        g_param_spec_uint(
            "height", "Height", "Capture height", 360, 2160, 1080, G_PARAM_READWRITE));
    g_object_class_install_property(object,
                                    PropertyFrameRate,
                                    g_param_spec_uint("framerate",
                                                      "Frame rate",
                                                      "Native sensor rate; no interpolation",
                                                      1,
                                                      60,
                                                      60,
                                                      G_PARAM_READWRITE));
    g_object_class_install_property(object, PropertyRequestedBuffers,
        g_param_spec_uint("capture-buffers", "Capture buffers", "Requested capture pool",
                          8, 12, 8, G_PARAM_READWRITE));
    g_object_class_install_property(object,
                                    PropertyPoolSize,
                                    g_param_spec_uint64("pool-size",
                                                        "Pool size",
                                                        "Actual physical capture buffers",
                                                        0,
                                                        G_MAXUINT64,
                                                        0,
                                                        G_PARAM_READABLE));
    g_object_class_install_property(object,
                                    PropertyLeasedPeak,
                                    g_param_spec_uint64("leased-peak",
                                                        "Lease peak",
                                                        "Distinct held capture buffer high-water",
                                                        0,
                                                        G_MAXUINT64,
                                                        0,
                                                        G_PARAM_READABLE));
    g_object_class_install_property(object,
                                    PropertyWaitMax,
                                    g_param_spec_uint64("dequeue-wait-max-us",
                                                        "Wait maximum",
                                                        "Maximum dequeue wait in microseconds",
                                                        0,
                                                        G_MAXUINT64,
                                                        0,
                                                        G_PARAM_READABLE));
    auto* element = GST_ELEMENT_CLASS(type);
    gst_element_class_set_static_metadata(element,
                                          "Single-FD IMX415 DMA camera",
                                          "Source/Video",
                                          "Lease-retained NV12 DMA-BUF capture",
                                          "RK3576 project");
    auto* caps = gst_caps_from_string("video/"
                                      "x-raw,format=NV12,width=(int)[640,3840],height=(int)[360,"
                                      "2160],framerate=(fraction)[1/1,60/1]");
    gst_element_class_add_pad_template(
        element, gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, caps));
    gst_caps_unref(caps);
    auto* base = GST_BASE_SRC_CLASS(type);
    base->start = start;
    base->stop = stop;
    base->unlock = unlock;
    base->get_caps = get_caps;
    GST_PUSH_SRC_CLASS(type)->create = create;
}

static void gst_rk_dma_camera_init(GstRkDmaCamera* self)
{
    self->state = new CameraState;
    gst_base_src_set_live(GST_BASE_SRC(self), TRUE);
    gst_base_src_set_format(GST_BASE_SRC(self), GST_FORMAT_TIME);
}

bool rkrobot::register_dma_camera()
{
    static std::once_flag once;
    static bool registered = false;
    std::call_once(once,
                   []
                   {
                       registered = gst_element_register(
                           nullptr, "rkdmacamerasrc", GST_RANK_NONE, gst_rk_dma_camera_get_type());
                   });
    return registered;
}
