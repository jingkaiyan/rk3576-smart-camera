#include "rkcam_gst_trace.hpp"
#include "qt_drm_preview.hpp"
#include "qt_atomic_display.hpp"
#include "gst_video_layout.hpp"
#include "qt_display_geometry.hpp"
#if RKROBOT_UI_K7
#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickWindow>
#include "third_party/qt-qpa-5.15.13/qplatformnativeinterface.h"
// The SDK 5.15.11 and Ubuntu 5.15.13 QPlatformNativeInterface headers match.
#if QT_VERSION != QT_VERSION_CHECK(5, 15, 11) && QT_VERSION != QT_VERSION_CHECK(5, 15, 13)
#error "Review the DRM QPA adapter before changing Qt versions"
#endif
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <gst/video/videooverlay.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <libdrm/drm_fourcc.h>
#include <atomic>
#include <deque>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <unistd.h>
#include <fcntl.h>

namespace rkrobot
{
namespace
{
struct Property
{
    uint32_t id{};
    uint64_t value{};
};

Property property(int fd, uint32_t object, const char* name)
{
    Property result;
    auto* properties = drmModeObjectGetProperties(fd, object, DRM_MODE_OBJECT_PLANE);
    if (!properties)
    {
        return result;
    }
    for (uint32_t i = 0; i < properties->count_props; ++i)
    {
        auto* p = drmModeGetProperty(fd, properties->props[i]);
        if (p && std::strcmp(p->name, name) == 0)
        {
            result = {p->prop_id, properties->prop_values[i]};
        }
        if (p)
        {
            drmModeFreeProperty(p);
        }
    }
    drmModeFreeObjectProperties(properties);
    return result;
}

void set_property(int fd, uint32_t plane, const char* name, uint64_t value)
{
    const auto p = property(fd, plane, name);
    if (!p.id || drmModeObjectSetProperty(fd, plane, DRM_MODE_OBJECT_PLANE, p.id, value))
    {
        throw std::runtime_error(std::string("DRM plane property failed: ") + name);
    }
}
} // namespace

struct QtDrmPreview::State
{
    int fd{-1}; // Qt owns this descriptor.
    uint32_t plane{}, crtc{}, connector{}, ui_plane{};
    uint64_t original_ui_zpos{};
    bool configured{};
    GstPad* guard_pad{};
    gulong guard_id{};
    QRect rectangle;
    QRectF logical_rectangle;
    std::atomic<guint64> dma_frames{0}, cpu_maps{0}, rejected{0};
    std::deque<GstBuffer*> scanout_leases;
    std::unique_ptr<QtAtomicDisplay> atomic;
    GstAllocator* allocator{gst_dmabuf_allocator_new()};

    State()
    {
        g_object_set_data(G_OBJECT(allocator), "rk-drm-audit", this);
        allocator->mem_map = [](GstMemory* memory, gsize, GstMapFlags) -> gpointer
        {
            auto* self =
                static_cast<State*>(g_object_get_data(G_OBJECT(memory->allocator), "rk-drm-audit"));
            ++self->cpu_maps;
            return nullptr;
        };
        allocator->mem_map_full = [](GstMemory* memory, GstMapInfo* info, gsize size) -> gpointer
        {
            return memory->allocator->mem_map(memory, size, info->flags);
        };
    }

    ~State()
    {
        gst_object_unref(allocator);
    }

    static GstPadProbeReturn guard(GstPad* pad, GstPadProbeInfo* info, gpointer data)
    {
        const auto self = *static_cast<std::shared_ptr<State>*>(data);
        auto* input = GST_PAD_PROBE_INFO_BUFFER(info);
        auto* meta = gst_buffer_get_video_meta(input);
        auto* memory = gst_buffer_n_memory(input) == 1 ? gst_buffer_peek_memory(input, 0) : nullptr;
        gsize offset = 0, maximum = 0;
        const auto size = memory ? gst_memory_get_sizes(memory, &offset, &maximum) : 0;
        if (!memory || !gst_is_dmabuf_memory(memory) || offset || !meta
            || meta->format != GST_VIDEO_FORMAT_NV12 || meta->n_planes != 2 || meta->offset[0]
            || meta->stride[0] < static_cast<int>(meta->width) || meta->stride[1] != meta->stride[0]
            || meta->height % 2
            || meta->offset[1] < static_cast<gsize>(meta->stride[0]) * meta->height
            || meta->offset[1] + static_cast<gsize>(meta->stride[1]) * (meta->height / 2) > size)
        {
            ++self->rejected;
            GST_ELEMENT_ERROR(GST_ELEMENT(GST_OBJECT_PARENT(pad)),
                              STREAM,
                              FORMAT,
                              ("DRM requires single-FD linear NV12"),
                              (nullptr));
            return GST_PAD_PROBE_DROP;
        }
        // Rockchip's legacy plane update calls drm_atomic_commit. Do not
        // insert a separate vblank wait before that synchronous commit: doing
        // both makes a 60-Hz output deliver only 30 camera frames per second.
        // Hold two capture leases in addition to kmssink's last_buffer, and
        // never read the shared Qt DRM event queue from the video thread.
        if (!self->atomic)
        {
            self->scanout_leases.push_back(gst_buffer_ref(input));
            if (self->scanout_leases.size() > 2)
            {
                gst_buffer_unref(self->scanout_leases.front());
                self->scanout_leases.pop_front();
            }
        }
        const int fd = fcntl(gst_dmabuf_memory_get_fd(memory), F_DUPFD_CLOEXEC, 0);
        if (fd < 0)
        {
            ++self->rejected;
            return GST_PAD_PROBE_DROP;
        }
        auto* wrapped = gst_dmabuf_allocator_alloc(self->allocator, fd, size);
        if (!wrapped)
        {
            close(fd);
            ++self->rejected;
            return GST_PAD_PROBE_DROP;
        }

        // GstMemory survives shallow buffer copies. Retain the capture lease on
        // that memory until kmssink releases scanout; no early V4L2 QBUF.
        struct Lease
        {
            GstBuffer* input;
            std::shared_ptr<State> audit;
        };

        rkcam::mark(rkcam::Display,rkcam::identity(input));
        auto* lease = new Lease{gst_buffer_ref(input), self};
        gst_mini_object_set_qdata(GST_MINI_OBJECT(wrapped),
                                  g_quark_from_static_string("rk-drm-capture-lease"),
                                  lease,
                                  [](gpointer p)
                                  {
                                      auto* l = static_cast<Lease*>(p);
                                      rkcam::mark(rkcam::DisplayDone,rkcam::identity(l->input));
                                      gst_buffer_unref(l->input);
                                      delete l;
                                  });
        auto* output = gst_buffer_new();
        gst_buffer_append_memory(output, wrapped);
        gst_buffer_copy_into(output,
                             input,
                             static_cast<GstBufferCopyFlags>(GST_BUFFER_COPY_FLAGS
                                                             | GST_BUFFER_COPY_TIMESTAMPS
                                                             | GST_BUFFER_COPY_META),
                             0,
                             -1);
        if (!preserve_video_layout(output, *meta))
        {
            gst_buffer_unref(output);
            ++self->rejected;
            GST_ELEMENT_ERROR(GST_ELEMENT(GST_OBJECT_PARENT(pad)),
                              STREAM,
                              FORMAT,
                              ("Cannot preserve DMA video layout"),
                              (nullptr));
            return GST_PAD_PROBE_DROP;
        }
        GST_PAD_PROBE_INFO_DATA(info) = output;
        gst_buffer_unref(input);
        ++self->dma_frames;
        if (self->atomic)
        {
            self->atomic->stage(output);
        }
        return GST_PAD_PROBE_OK;
    }
};

QtDrmPreview::QtDrmPreview()
    : state_(std::make_shared<State>())
{
}

QtDrmPreview::~QtDrmPreview()
{
    disable();
}

void QtDrmPreview::configure(GstElement* sink, QQuickWindow* window, QQuickItem* viewport)
{
    auto& s = *state_;
    s.plane = s.ui_plane = 0;
    s.rectangle = {};
    if (QGuiApplication::platformName() != "eglfs")
    {
        throw std::runtime_error("DRM preview requires the guarded EGLFS/KMS launcher");
    }
    auto* native = QGuiApplication::platformNativeInterface();
    s.fd =
        static_cast<int>(reinterpret_cast<qintptr>(native->nativeResourceForIntegration("dri_fd")));
    s.crtc = static_cast<uint32_t>(reinterpret_cast<quintptr>(
        native->nativeResourceForScreen("dri_crtcid", window->screen())));
    s.connector = static_cast<uint32_t>(reinterpret_cast<quintptr>(
        native->nativeResourceForScreen("dri_connectorid", window->screen())));
    if (s.fd <= 0 || !s.crtc || !s.connector || drmIsMaster(s.fd) != 1)
    {
        throw std::runtime_error("Qt did not supply an active KMS master");
    }
    drmSetClientCap(s.fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
    auto* resources = drmModeGetResources(s.fd);
    auto* planes = drmModeGetPlaneResources(s.fd);
    int crtc_index = -1;
    if (resources)
    {
        for (int i = 0; i < resources->count_crtcs; ++i)
        {
            if (resources->crtcs[i] == s.crtc)
            {
                crtc_index = i;
            }
        }
    }
    if (planes && crtc_index >= 0)
    {
        for (uint32_t i = 0; i < planes->count_planes; ++i)
        {
            auto* p = drmModeGetPlane(s.fd, planes->planes[i]);
            if (!p)
            {
                continue;
            }
            if (p->crtc_id == s.crtc && p->fb_id)
            {
                s.ui_plane = p->plane_id;
            }
            bool nv12 = false;
            for (uint32_t j = 0; j < p->count_formats; ++j)
            {
                nv12 |= p->formats[j] == DRM_FORMAT_NV12;
            }
            if (!s.plane && !p->crtc_id && nv12 && (p->possible_crtcs & (1u << crtc_index))
                && property(s.fd, p->plane_id, "type").value == DRM_PLANE_TYPE_OVERLAY)
            {
                s.plane = p->plane_id;
            }
            drmModeFreePlane(p);
        }
    }
    if (planes)
    {
        drmModeFreePlaneResources(planes);
    }
    if (resources)
    {
        drmModeFreeResources(resources);
    }
    if (!s.plane || !s.ui_plane)
    {
        throw std::runtime_error("No free NV12 overlay on Qt's CRTC");
    }
    s.original_ui_zpos = property(s.fd, s.ui_plane, "zpos").value;
    s.configured = true;
    set_property(s.fd, s.ui_plane, "zpos", 1);
    set_property(s.fd, s.ui_plane, "pixel blend mode", 0);
    if (unified_atomic_display())
    {
        s.atomic = std::make_unique<QtAtomicDisplay>();
        s.atomic->configure(s.fd, s.crtc, s.plane, window, sink);
        g_object_set(sink, "sync", FALSE, "enable-last-sample", FALSE, nullptr);
    }
    else
    {
        auto* props = gst_structure_new("plane-properties",
                                        "zpos",
                                        G_TYPE_UINT64,
                                        guint64{0},
                                        "COLOR_ENCODING",
                                        G_TYPE_UINT64,
                                        guint64{1},
                                        "COLOR_RANGE",
                                        G_TYPE_UINT64,
                                        guint64{1},
                                        nullptr);
        g_object_set(sink,
                     "fd",
                     s.fd,
                     "connector-id",
                     static_cast<int>(s.connector),
                     "plane-id",
                     static_cast<int>(s.plane),
                     "force-modesetting",
                     FALSE,
                     "can-scale",
                     TRUE,
                     // Qt owns the shared DRM event queue. A second reader can
                     // consume Qt flip events and deadlock shutdown. SetPlane
                     // itself still uses the kernel display commit path.
                     "skip-vsync",
                     TRUE,
                     "sync",
                     FALSE,
                     "enable-last-sample",
                     FALSE,
                     "plane-properties",
                     props,
                     nullptr);
        gst_structure_free(props);
    }
    auto* pad = gst_element_get_static_pad(sink, "sink");
    s.guard_pad = pad;
    s.guard_id = gst_pad_add_probe(pad,
                                   GST_PAD_PROBE_TYPE_BUFFER,
                                   State::guard,
                                   new std::shared_ptr<State>(state_),
                                   [](gpointer p)
                                   {
                                       delete static_cast<std::shared_ptr<State>*>(p);
                                   });
    update_rectangle(sink, viewport);
}

void QtDrmPreview::update_rectangle(GstElement* sink, QQuickItem* viewport)
{
    auto* window = viewport->window();
    if (!window)
    {
        throw std::runtime_error("DRM viewport has no window");
    }
    const auto geometry = camera_display_geometry(
        viewport->mapRectToScene(QRectF(0, 0, viewport->width(), viewport->height())),
        QSizeF(window->size()),
        window->devicePixelRatio());
    const auto rect = geometry.pixels;
    if (state_->atomic)
    {
        state_->atomic->rectangle(rect);
        state_->rectangle = rect;
    }
    else if (rect != state_->rectangle)
    {
        if (!gst_video_overlay_set_render_rectangle(
                GST_VIDEO_OVERLAY(sink), rect.x(), rect.y(), rect.width(), rect.height()))
        {
            throw std::runtime_error("Cannot position DRM plane");
        }
        state_->rectangle = rect;
    }
    state_->logical_rectangle = geometry.logical;
}

QRectF QtDrmPreview::display_rect() const
{
    return state_->logical_rectangle;
}

void QtDrmPreview::disable()
{
    auto& s = *state_;
    if (s.guard_pad)
    {
        gst_pad_remove_probe(s.guard_pad, s.guard_id);
        gst_object_unref(s.guard_pad);
        s.guard_pad = nullptr;
    }
    if (!s.configured)
    {
        return;
    }
    if (s.atomic)
    {
        s.atomic->disable();
    }
    if (!s.atomic && drmModeSetPlane(s.fd, s.plane, s.crtc, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0) != 0)
    {
        // The old scanout may still use capture memory. Do not run destructors
        // that could QBUF it. Process exit lets the kernel close DRM and V4L2
        // together; the display supervisor restores the desktop separately.
        std::fprintf(
            stderr, "DRM disable failed; capture leases retained: %s\n", std::strerror(errno));
        _exit(71);
    }
    const auto p = property(s.fd, s.ui_plane, "zpos");
    if (p.id)
    {
        drmModeObjectSetProperty(s.fd, s.ui_plane, DRM_MODE_OBJECT_PLANE, p.id, s.original_ui_zpos);
    }
    s.configured = false;
    s.logical_rectangle = {};
    for (auto* buffer : s.scanout_leases)
    {
        gst_buffer_unref(buffer);
    }
    s.scanout_leases.clear();
}

std::uint64_t QtDrmPreview::presented_input_ns() const
{
    return state_->atomic ? state_->atomic->presented_input_ns() : 0;
}

QJsonObject QtDrmPreview::report() const
{
    const auto& s = *state_;
    return {{"unified_atomic", s.atomic ? s.atomic->report() : QJsonObject{}},
            {"presented_frames",
             s.atomic ? s.atomic->report().value("presented_frames") : QJsonValue()},
            {"backend", "DRM NV12 overlay; Qt ARGB UI above"},
            {"plane", int(s.plane)},
            {"crtc", int(s.crtc)},
            {"ui_plane", int(s.ui_plane)},
            {"dma_frames", qint64(s.dma_frames.load())},
            {"cpu_map_attempts", qint64(s.cpu_maps.load())},
            {"rejected_buffers", qint64(s.rejected.load())},
            {"scanout_sync",
             s.atomic ? "Qt atomic request; CRTC fences retain in-flight capture leases"
                      : "kernel plane commit; two capture leases retained; no second event reader"},
            {"rga_used", false},
            {"video_gl_upload_used", false},
            {"scope", "camera preview branch only"}};
}

QJsonObject QtDrmPreview::mirror_report() const
{
    return state_->atomic ? state_->atomic->mirror_report() : QJsonObject{};
}
} // namespace rkrobot

#else
#include <stdexcept>

namespace rkrobot
{
struct QtDrmPreview::State
{
};

QtDrmPreview::QtDrmPreview() = default;
QtDrmPreview::~QtDrmPreview() = default;

void QtDrmPreview::configure(GstElement*, QQuickWindow*, QQuickItem*)
{
    throw std::runtime_error("DRM camera preview requires K7");
}

void QtDrmPreview::update_rectangle(GstElement*, QQuickItem*)
{
}

QRectF QtDrmPreview::display_rect() const
{
    return {};
}

void QtDrmPreview::disable()
{
}

std::uint64_t QtDrmPreview::presented_input_ns() const
{
    return 0;
}

QJsonObject QtDrmPreview::report() const
{
    return {{"available", false}};
}

QJsonObject QtDrmPreview::mirror_report() const
{
    return {};
}
} // namespace rkrobot
#endif
