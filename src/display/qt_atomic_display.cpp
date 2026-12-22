#include "thread_policy.hpp"
#include <array>
#include <QJsonArray>
#include "qt_atomic_display.hpp"
#include "qt_atomic_mirror.hpp"
#include "bounded_frame_queue.hpp"
#include <QGuiApplication>
#include <QQuickWindow>
#include <QMetaObject>
#include <QFile>
#include <QSaveFile>
#include <QJsonDocument>
#include <QDir>
#include <atomic>
#include <mutex>
#include <future>
#include <chrono>
#include <map>
#include <deque>
#include <stdexcept>
#if RKROBOT_UI_K7
#include "camera_capture.hpp"
#include "third_party/qt-qpa-5.15.13/qplatformnativeinterface.h"
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <libdrm/drm_fourcc.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <sys/ioctl.h>
#include <linux/sync_file.h>
#include <cstring>

namespace rkrobot
{
bool unified_atomic_display()
{
    return qEnvironmentVariableIntValue("RKROBOT_UNIFIED_ATOMIC") == 1;
}

namespace
{
using Buffer = std::shared_ptr<GstBuffer>;

Buffer retain(GstBuffer* buffer)
{
    return Buffer(gst_buffer_ref(buffer), gst_buffer_unref);
}

unsigned property(int fd, unsigned object, unsigned type, const char* name)
{
    auto* list = drmModeObjectGetProperties(fd, object, type);
    unsigned id = 0;
    if (!list)
    {
        return 0;
    }
    for (unsigned i = 0; i < list->count_props; ++i)
    {
        auto* p = drmModeGetProperty(fd, list->props[i]);
        if (p)
        {
            if (std::strcmp(p->name, name) == 0)
            {
                id = p->prop_id;
            }
            drmModeFreeProperty(p);
        }
    }
    drmModeFreeObjectProperties(list);
    return id;
}

void require(bool value, const char* detail)
{
    if (!value)
    {
        throw std::runtime_error(detail);
    }
}

bool finish_fence(int& fd, bool wait)
{
    if (fd < 0)
    {
        std::fprintf(stderr, "Missing unified KMS out-fence; stopping safely\n");
        _exit(71);
    }
    pollfd p{fd, POLLIN, 0};
    int result;
    do
    {
        result = poll(&p, 1, wait ? 2000 : 0);
    } while (result < 0 && errno == EINTR);
    if (result == 0 && !wait)
    {
        return false;
    }
    if (result <= 0 || !(p.revents & POLLIN))
    {
        std::fprintf(stderr, "Unified KMS fence timeout\n");
        _exit(71);
    }
    sync_file_info info{};
    if (ioctl(fd, SYNC_IOC_FILE_INFO, &info) != 0 || info.status <= 0)
    {
        _exit(71);
    }
    close(fd);
    fd = -1;
    return true;
}
} // namespace

struct QtAtomicDisplay::Impl : std::enable_shared_from_this<QtAtomicDisplay::Impl>
{
    int fd{-1};
    unsigned crtc{}, plane{}, out_fence{};
    GstElement* sink{};
    QQuickWindow* window{};
    std::atomic<bool> enabled{false}, update_posted{false};
    std::atomic<std::uint64_t> staged{0}, presented{0}, replaced{0}, commits{0}, errors{0},
        cache_entries{0}, stream_retired_submissions{0};
    std::mutex incoming_mutex, render_mutex;
    Buffer current, candidate;

    struct PendingFrame
    {
        Buffer buffer;
        std::uint64_t serial{};
    };

    // Replace only an unsubmitted frame. Submitted and current buffers
    // keep their separate scanout lifetimes.
    static constexpr int pending_capacity = 1;
    BoundedFrameQueue<PendingFrame, pending_capacity> pending;
    std::atomic<unsigned> pending_count{0};

    struct Submission
    {
        Buffer buffer;
        std::uint64_t serial{};
        int fence{-1};
    };

    std::deque<Submission> submitted;
    std::atomic<unsigned> in_flight{0};
    std::atomic<std::uint64_t> presented_input{0};
    const bool audit_age = !qEnvironmentVariableIsEmpty("RKROBOT_4K_BUFFER_AUDIT");
    // One bucket per whole millisecond, last bucket covers ages >= 512 ms.
    std::array<std::atomic<std::uint64_t>, 513> frame_age{};

    std::uint64_t serial{}, current_serial{}, candidate_serial{};

    struct Framebuffer
    {
        unsigned id{}, handle{};
    };

    std::map<std::pair<dev_t, ino_t>, Framebuffer> cache;
    std::map<std::string, unsigned> properties;
    QRect rect;
    int fence{-1};
    bool prepared{};
    std::unique_lock<std::mutex> render_lock;
    QMetaObject::Connection before, after, swapped;
    QString directory{qEnvironmentVariable("RKROBOT_DRM_REMOTE_DIR")};
    std::unique_ptr<QtAtomicMirror> mirror;
    std::atomic<std::uint64_t> mirror_frames{0}, mirror_errors{0}, mirror_skips{0};
    std::atomic<bool> publish_pending{false};
    gint64 last_mirror{};
    std::future<void> publishing;

    void request()
    {
        if (!enabled || update_posted.exchange(true))
        {
            return;
        }
        auto* w = window;
        QMetaObject::invokeMethod(
            w,
            [weak = std::weak_ptr<Impl>(shared_from_this()), w]
            {
                if (auto self = weak.lock())
                {
                    self->update_posted = false;
                    if (self->enabled)
                    {
                        w->update();
                    }
                }
            },
            Qt::QueuedConnection);
    }

    void fail(const char* text)
    {
        ++errors;
        GST_ELEMENT_ERROR(
            sink, RESOURCE, FAILED, ("Unified atomic display failed: %s", text), (nullptr));
    }

    unsigned framebuffer(GstBuffer* buffer)
    {
        auto* meta = gst_buffer_get_video_meta(buffer);
        auto* memory = gst_buffer_peek_memory(buffer, 0);
        require(meta && gst_is_dmabuf_memory(memory), "Invalid atomic DMA metadata");
        const int dma = gst_dmabuf_memory_get_fd(memory);

        struct stat info
        {
        };

        require(fstat(dma, &info) == 0, "Cannot identify DMA buffer");
        auto key = std::make_pair(info.st_dev, info.st_ino);
        auto old = cache.find(key);
        if (old != cache.end())
        {
            return old->second.id;
        }
        require(cache.size() < rkvision::kMaxCaptureBuffers,
                "Atomic framebuffer cache exceeds capture pool budget");
        Framebuffer value;
        require(drmPrimeFDToHandle(fd, dma, &value.handle) == 0,
                "Cannot import atomic DMA framebuffer");
        unsigned handles[4]{value.handle, value.handle, 0, 0};
        unsigned pitches[4]{unsigned(meta->stride[0]), unsigned(meta->stride[1]), 0, 0};
        unsigned offsets[4]{unsigned(meta->offset[0]), unsigned(meta->offset[1]), 0, 0};
        if (drmModeAddFB2(fd,
                          meta->width,
                          meta->height,
                          DRM_FORMAT_NV12,
                          handles,
                          pitches,
                          offsets,
                          &value.id,
                          0)
            != 0)
        {
            drm_gem_close close_handle{};
            close_handle.handle = value.handle;
            drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &close_handle);
            throw std::runtime_error("Cannot create atomic NV12 framebuffer");
        }
        cache.emplace(key, value);
        cache_entries = cache.size();
        return value.id;
    }

    void retire(bool wait)
    {
        while (!submitted.empty())
        {
            auto& front = submitted.front();
            if (!finish_fence(front.fence, wait))
            {
                return;
            }
            if (front.serial != current_serial)
            {
                ++presented;
                const auto pts = GST_BUFFER_PTS(front.buffer.get());
                const auto base = gst_element_get_base_time(sink);
                if (GST_CLOCK_TIME_IS_VALID(pts) && GST_CLOCK_TIME_IS_VALID(base))
                {
                    presented_input = base + pts;
                    if (audit_age)
                    {
                        const auto now = gst_util_get_timestamp();
                        if (now >= base + pts)
                        {
                            const auto ms = (now - (base + pts)) / GST_MSECOND;
                            ++frame_age[std::min<std::uint64_t>(ms, frame_age.size() - 1)];
                            g_printerr("pool_audit stage=display-retire input_us=%llu at_us=%llu\n",
                                       static_cast<unsigned long long>((base + pts) / GST_USECOND),
                                       static_cast<unsigned long long>(now / GST_USECOND));
                        }
                    }
                }
            }
            current = std::move(front.buffer);
            current_serial = front.serial;
            submitted.pop_front();
            in_flight = submitted.size();
        }
    }

    void prepare()
    {
        if (prepared)
        {
            _exit(71);
        }
        render_lock = std::unique_lock<std::mutex>(render_mutex);
        if (!enabled)
        {
            render_lock.unlock();
            return;
        }
        drmModeAtomicReq* transaction = nullptr;
        int mark = 0;
        try
        {
            retire(false);
            require(submitted.size() < 3, "Qt scanout completion queue exceeded its bound");
            {
                std::lock_guard<std::mutex> lock(incoming_mutex);
                if (!pending.empty())
                {
                    auto next = pending.take();
                    pending_count = pending.size();
                    candidate = std::move(next.buffer);
                    candidate_serial = next.serial;
                }
                else if (!submitted.empty())
                {
                    candidate = submitted.back().buffer;
                    candidate_serial = submitted.back().serial;
                }
                else
                {
                    candidate = current;
                    candidate_serial = current_serial;
                }
            }
            if (!candidate)
            {
                render_lock.unlock();
                return;
            }
            auto* native = QGuiApplication::platformNativeInterface();
            auto* request = static_cast<drmModeAtomicReq*>(
                native->nativeResourceForIntegration("dri_atomic_request"));
            require(request, "Qt shared atomic request is unavailable");
            transaction = request;
            mark = drmModeAtomicGetCursor(request);
            const auto fb = framebuffer(candidate.get());
            auto* meta = gst_buffer_get_video_meta(candidate.get());
            auto add = [&](const char* name, std::uint64_t value)
            {
                require(drmModeAtomicAddProperty(request, plane, properties.at(name), value) >= 0,
                        "Cannot append video plane state");
            };
            add("FB_ID", fb);
            add("CRTC_ID", crtc);
            add("SRC_X", 0);
            add("SRC_Y", 0);
            add("SRC_W", std::uint64_t(meta->width) << 16);
            add("SRC_H", std::uint64_t(meta->height) << 16);
            add("CRTC_X", rect.x());
            add("CRTC_Y", rect.y());
            add("CRTC_W", rect.width());
            add("CRTC_H", rect.height());
            for (const auto& entry : {std::make_pair("zpos", 0ULL),
                                      std::make_pair("COLOR_ENCODING", 1ULL),
                                      std::make_pair("COLOR_RANGE", 1ULL)})
            {
                if (properties.count(entry.first))
                {
                    add(entry.first, entry.second);
                }
            }
            fence = -1;
            require(drmModeAtomicAddProperty(
                        request, crtc, out_fence, reinterpret_cast<std::uintptr_t>(&fence))
                        >= 0,
                    "Cannot append CRTC completion fence");
            prepared = true;
        }
        catch (const std::exception& e)
        {
            if (transaction)
            {
                drmModeAtomicSetCursor(transaction, mark);
            }
            fail(e.what());
            candidate.reset();
            render_lock.unlock();
        }
    }

    void publish(QByteArray pixels, QSize size)
    {
        try
        {
            // RGBA bottom-up from GL -> little-endian ARGB top-down for x11vnc.
            QByteArray packed(pixels.size(), Qt::Uninitialized);
            for (int y = 0; y < size.height(); ++y)
            {
                for (int x = 0; x < size.width(); ++x)
                {
                    const int source = ((size.height() - 1 - y) * size.width() + x) * 4;
                    const int dest = (y * size.width() + x) * 4;
                    packed[dest] = pixels[source + 2];
                    packed[dest + 1] = pixels[source + 1];
                    packed[dest + 2] = pixels[source];
                    packed[dest + 3] = pixels[source + 3];
                }
            }
            QFile file(QDir(directory).filePath("frame.rgb"));
            require(file.open(QIODevice::ReadWrite), "Cannot publish atomic mirror");
            file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            if (file.size() != packed.size())
            {
                require(file.resize(packed.size()), "Cannot size atomic mirror");
            }
            require(file.write(packed) == packed.size() && file.flush(),
                    "Cannot write atomic mirror");
            file.close();
            const auto frames = ++mirror_frames;
            QSaveFile meta(QDir(directory).filePath("ready.json"));
            require(meta.open(QIODevice::WriteOnly), "Cannot publish mirror metadata");
            const auto data =
                QJsonDocument(
                    QJsonObject{{"width", size.width()},
                                {"height", size.height()},
                                {"format", "ARGB8888"},
                                {"frames", qint64(frames)},
                                {"display_presented_frames", qint64(presented.load())},
                                {"display_staged_frames", qint64(staged.load())},
                                {"atomic_commits", qint64(commits.load())},
                                {"display_errors", qint64(errors.load())},
                                {"framebuffer_cache_entries", qint64(cache_entries.load())},
                                {"in_flight", int(in_flight.load())},
                                {"monotonic_us", qint64(g_get_monotonic_time())},
                                {"pid", int(getpid())},
                                {"remote_cpu_copy", true},
                                {"capture_method", "GPU composition; no KMS writeback"}})
                    .toJson();
            require(meta.write(data) == data.size() && meta.commit(),
                    "Cannot commit mirror metadata");
        }
        catch (const std::exception& e)
        {
            ++mirror_errors;
            qWarning("Atomic mirror: %s", e.what());
        }
        publish_pending = false;
    }

    void capture()
    {
        if (!prepared || directory.isEmpty() || mirror_errors)
        {
            return;
        }
        const auto now = g_get_monotonic_time();
        if (now - last_mirror < 333333)
        {
            return;
        }
        if (publishing.valid()
            && publishing.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            ++mirror_skips;
            return;
        }
        if (publishing.valid())
        {
            publishing.get();
        }
        try
        {
            const QSize size = window->size() * window->devicePixelRatio();
            auto job = mirror->prepare(candidate.get(), size, rect);
            window->resetOpenGLState();
            publish_pending = true;
            publishing = std::async(std::launch::async,
                                    [this, job = std::move(job), size]() mutable
                                    {
                                        try
                                        {
                                            publish(job(), size);
                                        }
                                        catch (const std::exception& e)
                                        {
                                            ++mirror_errors;
                                            publish_pending = false;
                                            qWarning("Atomic mirror worker: %s", e.what());
                                        }
                                    });
            last_mirror = now;
        }
        catch (const std::exception& e)
        {
            window->resetOpenGLState();
            publish_pending = false;
            ++mirror_errors;
            qWarning("Atomic mirror: %s", e.what());
        }
    }

    void complete()
    {
        if (!prepared)
        {
            return;
        }
        // Qt owns page-flip events. Keep the lease with its fence and allow
        // rendering of the next frame to overlap this frame's scanout wait.
        if (fence < 0)
        {
            _exit(71);
        }
        submitted.push_back({std::move(candidate), candidate_serial, fence});
        fence = -1;
        in_flight = submitted.size();
        ++commits;
        retire(false);
        prepared = false;
        render_lock.unlock();
        bool needs_frame = false;
        {
            std::lock_guard<std::mutex> lock(incoming_mutex);
            needs_frame = !pending.empty();
        }
        if (needs_frame)
        {
            request();
        }
    }
};

QtAtomicDisplay::QtAtomicDisplay()
    : impl_(std::make_shared<Impl>())
{
}

QtAtomicDisplay::~QtAtomicDisplay()
{
    disable();
}

void QtAtomicDisplay::configure(
    int fd, unsigned crtc, unsigned plane, QQuickWindow* w, GstElement* sink)
{
    auto& s = *impl_;
    s.fd = fd;
    s.crtc = crtc;
    s.plane = plane;
    s.window = w;
    s.sink = sink;
    for (const char* name : {"FB_ID",
                             "CRTC_ID",
                             "SRC_X",
                             "SRC_Y",
                             "SRC_W",
                             "SRC_H",
                             "CRTC_X",
                             "CRTC_Y",
                             "CRTC_W",
                             "CRTC_H"})
    {
        auto id = property(fd, plane, DRM_MODE_OBJECT_PLANE, name);
        require(id, "Missing atomic plane property");
        s.properties[name] = id;
    }
    for (const char* name : {"zpos", "COLOR_ENCODING", "COLOR_RANGE"})
    {
        auto id = property(fd, plane, DRM_MODE_OBJECT_PLANE, name);
        if (id)
        {
            s.properties[name] = id;
        }
    }
    if (!s.directory.isEmpty())
    {
        s.mirror = std::make_unique<QtAtomicMirror>(w->format());
    }
    s.out_fence = property(fd, crtc, DRM_MODE_OBJECT_CRTC, "OUT_FENCE_PTR");
    require(s.out_fence, "CRTC out-fence is unavailable");
    s.enabled = true;
    s.before = QObject::connect(
        w,
        &QQuickWindow::beforeRendering,
        w,
        [p = impl_]
        {
            threads::apply(threads::Role::Render);
            p->prepare();
        },
        Qt::DirectConnection);
    s.after = QObject::connect(
        w,
        &QQuickWindow::afterRendering,
        w,
        [p = impl_]
        {
            p->capture();
        },
        Qt::DirectConnection);
    s.swapped = QObject::connect(
        w,
        &QQuickWindow::frameSwapped,
        w,
        [p = impl_]
        {
            p->complete();
        },
        Qt::DirectConnection);
}

void QtAtomicDisplay::rectangle(QRect rect)
{
    std::lock_guard<std::mutex> lock(impl_->render_mutex);
    impl_->rect = rect;
}

void QtAtomicDisplay::stage(GstBuffer* buffer)
{
    auto& s = *impl_;
    {
        // A completed scanout must not wait for another GUI render to return
        // its old buffer. The streaming thread only polls, never waits on KMS.
        std::unique_lock<std::mutex> render(s.render_mutex, std::try_to_lock);
        if (render.owns_lock() && s.enabled)
        {
            const auto before = s.submitted.size();
            s.retire(false);
            s.stream_retired_submissions += before - s.submitted.size();
        }
    }
    {
        std::lock_guard<std::mutex> lock(s.incoming_mutex);
        if (!s.enabled)
        {
            return;
        }
        if (s.pending.push({retain(buffer), ++s.serial}))
        {
            ++s.replaced;
        }
        s.pending_count = s.pending.size();
        ++s.staged;
    }
    s.request();
}

void QtAtomicDisplay::disable()
{
    auto& s = *impl_;
    if (!s.enabled.exchange(false))
    {
        return;
    }
    std::lock_guard<std::mutex> lock(s.render_mutex);
    QObject::disconnect(s.before);
    QObject::disconnect(s.after);
    QObject::disconnect(s.swapped);
    s.retire(true);
    if (drmModeSetPlane(s.fd, s.plane, s.crtc, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0) != 0)
    {
        _exit(71);
    }
    if (s.publishing.valid())
    {
        s.publishing.get();
    }
    s.mirror.reset();
    {
        std::lock_guard<std::mutex> incoming(s.incoming_mutex);
        s.pending.clear();
        s.pending_count = 0;
    }
    s.current.reset();
    s.candidate.reset();
    for (auto& item : s.cache)
    {
        drmModeRmFB(s.fd, item.second.id);
        drm_gem_close close_handle{};
        close_handle.handle = item.second.handle;
        drmIoctl(s.fd, DRM_IOCTL_GEM_CLOSE, &close_handle);
    }
    s.cache.clear();
    s.cache_entries = 0;
}

std::uint64_t QtAtomicDisplay::presented_input_ns() const
{
    return impl_->enabled ? impl_->presented_input.load() : 0;
}

QJsonObject QtAtomicDisplay::report() const
{
    const auto& s = *impl_;
    QJsonArray age_histogram;
    if (s.audit_age)
    {
        for (const auto& bucket : s.frame_age)
            age_histogram.append(qint64(bucket.load()));
    }
    return {{"frame_age_at_fence_retire_ms", age_histogram},
            {"staged_frames", qint64(s.staged.load())},
            {"presented_frames", qint64(s.presented.load())},
            {"replaced_pending_frames", qint64(s.replaced.load())},
            {"pending_capacity", Impl::pending_capacity},
            {"presented_input_clock_ns", static_cast<qint64>(s.presented_input.load())},
            {"pending_frames", int(s.pending_count.load())},
            {"framebuffer_cache_entries", qint64(s.cache_entries.load())},
            {"atomic_commits", qint64(s.commits.load())},
            {"stream_retired_submissions", qint64(s.stream_retired_submissions.load())},
            {"in_flight", int(s.in_flight.load())},
            {"errors", qint64(s.errors.load())},
            {"commit_owner", "Qt shared atomic request; CRTC out-fence retirement"}};
}

QJsonObject QtAtomicDisplay::mirror_report() const
{
    const auto& s = *impl_;
    return {{"requested", !s.directory.isEmpty()},
            {"frames", qint64(s.mirror_frames.load())},
            {"errors", qint64(s.mirror_errors.load())},
            {"busy_skips", qint64(s.mirror_skips.load())},
            {"publish_pending", s.publish_pending.load()},
            {"capture_limit_fps", 3},
            {"scope", "GPU NV12 + UI composition; CPU readback only for VNC; no KMS writeback"}};
}
} // namespace rkrobot
#else
namespace rkrobot
{
bool unified_atomic_display()
{
    return false;
}

struct QtAtomicDisplay::Impl
{
};

QtAtomicDisplay::QtAtomicDisplay()
    : impl_(std::make_shared<Impl>())
{
}

QtAtomicDisplay::~QtAtomicDisplay() = default;

void QtAtomicDisplay::configure(int, unsigned, unsigned, QQuickWindow*, GstElement*)
{
    throw std::runtime_error("K7 only");
}

void QtAtomicDisplay::rectangle(QRect)
{
}

void QtAtomicDisplay::stage(GstBuffer*)
{
}

void QtAtomicDisplay::disable()
{
}

std::uint64_t QtAtomicDisplay::presented_input_ns() const
{
    return 0;
}

QJsonObject QtAtomicDisplay::report() const
{
    return {};
}

QJsonObject QtAtomicDisplay::mirror_report() const
{
    return {};
}
} // namespace rkrobot
#endif
