#include "drm_writeback.hpp"
#include <QJsonDocument>
#include <QSaveFile>
#include <QDir>
#include <atomic>
#include <stdexcept>
#if RKROBOT_UI_K7
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <libdrm/drm_fourcc.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <poll.h>
#include <unistd.h>
#include <cstring>
#include <cerrno>
#include <cstdio>

namespace rkrobot
{
namespace
{
uint32_t property(int fd, uint32_t id, const char* name, uint64_t* value = nullptr)
{
    auto* list = drmModeObjectGetProperties(fd, id, DRM_MODE_OBJECT_CONNECTOR);
    uint32_t found = 0;
    if (!list)
    {
        return 0;
    }
    for (uint32_t i = 0; i < list->count_props; ++i)
    {
        auto* p = drmModeGetProperty(fd, list->props[i]);
        if (p && std::strcmp(p->name, name) == 0)
        {
            found = p->prop_id;
            if (value)
            {
                *value = list->prop_values[i];
            }
        }
        if (p)
        {
            drmModeFreeProperty(p);
        }
    }
    drmModeFreeObjectProperties(list);
    return found;
}

void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(std::string(message) + ": " + std::strerror(errno));
    }
}
} // namespace

struct DrmWriteback::Impl
{
    int fd;
    uint32_t crtc, connector{}, crtc_prop{}, fb_prop{}, fence_prop{}, fb{}, handle{}, pitch{},
        width{}, height{};
    uint64_t bytes{};
    bool have_frame{};
    void* mapped{MAP_FAILED};
    QString directory;
    std::atomic<quint64> frames{0};

    Impl(int value, uint32_t output, QString path)
        : fd(value),
          crtc(output),
          directory(std::move(path))
    {
    }

    ~Impl()
    {
        if (fb)
        {
            drmModeRmFB(fd, fb);
        }
        if (mapped != MAP_FAILED)
        {
            munmap(mapped, bytes);
        }
        if (handle)
        {
            drm_mode_destroy_dumb d{};
            d.handle = handle;
            ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
        }
    }

    void initialize()
    {
        require(drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0, "Enable atomic API");
        require(drmSetClientCap(fd, DRM_CLIENT_CAP_WRITEBACK_CONNECTORS, 1) == 0,
                "Expose writeback");
        auto* mode = drmModeGetCrtc(fd, crtc);
        require(mode && mode->mode_valid, "Read active CRTC");
        width = mode->mode.hdisplay;
        height = mode->mode.vdisplay;
        drmModeFreeCrtc(mode);
        auto* resources = drmModeGetResources(fd);
        require(resources, "Read connectors");
        for (int i = 0; i < resources->count_connectors; ++i)
        {
            auto* c = drmModeGetConnector(fd, resources->connectors[i]);
            if (c && c->connector_type == DRM_MODE_CONNECTOR_WRITEBACK)
            {
                connector = c->connector_id;
            }
            if (c)
            {
                drmModeFreeConnector(c);
            }
        }
        drmModeFreeResources(resources);
        require(connector, "No writeback connector");
        crtc_prop = property(fd, connector, "CRTC_ID");
        fb_prop = property(fd, connector, "WRITEBACK_FB_ID");
        fence_prop = property(fd, connector, "WRITEBACK_OUT_FENCE_PTR");
        require(crtc_prop && fb_prop && fence_prop, "Incomplete writeback API");
        uint64_t blob = 0;
        property(fd, connector, "WRITEBACK_PIXEL_FORMATS", &blob);
        auto* formats = drmModeGetPropertyBlob(fd, blob);
        bool argb = false;
        if (formats)
        {
            for (uint32_t i = 0; i < formats->length / 4; ++i)
            {
                argb |= static_cast<uint32_t*>(formats->data)[i] == DRM_FORMAT_ARGB8888;
            }
            drmModeFreePropertyBlob(formats);
        }
        require(argb, "ARGB8888 writeback unavailable");
        drm_mode_create_dumb allocation{};
        allocation.width = width;
        allocation.height = height;
        allocation.bpp = 32;
        require(ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &allocation) == 0, "Allocate capture buffer");
        handle = allocation.handle;
        pitch = allocation.pitch;
        bytes = allocation.size;
        uint32_t handles[4] = {handle}, pitches[4] = {pitch}, offsets[4] = {0};
        require(
            drmModeAddFB2(fd, width, height, DRM_FORMAT_ARGB8888, handles, pitches, offsets, &fb, 0)
                == 0,
            "Create capture FB");
        drm_mode_map_dumb mapping{};
        mapping.handle = handle;
        require(ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mapping) == 0, "Map capture offset");
        mapped = mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, mapping.offset);
        require(mapped != MAP_FAILED, "Map completed capture");
        require(QDir(directory).exists(), "Remote output directory missing");
    }
};

DrmWriteback::DrmWriteback(int fd, unsigned crtc, QString directory)
    : impl_(std::make_unique<Impl>(fd, crtc, std::move(directory)))
{
    impl_->initialize();
}

DrmWriteback::~DrmWriteback() = default;

void DrmWriteback::capture()
{
    auto& s = *impl_;
    auto* request = drmModeAtomicAlloc();
    require(request, "Allocate atomic request");
    int fence = -1;
    const bool added =
        drmModeAtomicAddProperty(request, s.connector, s.crtc_prop, s.crtc) >= 0
        && drmModeAtomicAddProperty(request, s.connector, s.fb_prop, s.fb) >= 0
        && drmModeAtomicAddProperty(
               request, s.connector, s.fence_prop, reinterpret_cast<uintptr_t>(&fence))
               >= 0;
    if (!added)
    {
        drmModeAtomicFree(request);
        require(false, "Build writeback request");
    }
    // The board driver rejected NONBLOCK for this writeback operation. Keep
    // synchronous submission and the completion-fence barrier below.
    const int result = drmModeAtomicCommit(s.fd, request, 0, nullptr);
    const int saved = errno;
    drmModeAtomicFree(request);
    errno = saved;
    require(result == 0, "Submit writeback");
    if (fence < 0)
    {
        std::fprintf(stderr, "Writeback has no completion fence; stopping display session\n");
        _exit(71);
    }
    pollfd wait{fence, POLLIN, 0};
    int ready;
    do
    {
        ready = poll(&wait, 1, 2000);
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0 || !(wait.revents & POLLIN))
    {
        // The API has no cancellation. Do not resume commits or free a buffer
        // whose writeback completion is unknown. The supervisor restores X11.
        std::fprintf(stderr, "Writeback fence timeout; stopping display session\n");
        _exit(71);
    }
    close(fence);
    s.have_frame = true;
}

void DrmWriteback::publish()
{
    auto& s = *impl_;
    require(s.have_frame, "No completed writeback frame");
    // x11vnc 0.9.16 keeps this file descriptor open between scans.
    // Keep its inode stable; only this remote copy can race a VNC scan.
    // The hardware writeback itself has completed before publishing.
    QByteArray packed(int(s.width * s.height * 4), Qt::Uninitialized);
    for (uint32_t y = 0; y < s.height; ++y)
    {
        std::memcpy(packed.data() + y * s.width * 4,
                    static_cast<const char*>(s.mapped) + y * s.pitch,
                    s.width * 4);
    }
    QFile frame(QDir(s.directory).filePath("frame.rgb"));
    require(frame.open(QIODevice::ReadWrite), "Open remote frame");
    frame.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (frame.size() != packed.size())
    {
        require(frame.resize(packed.size()), "Size remote frame");
    }
    require(frame.write(packed) == packed.size() && frame.flush(), "Publish remote frame");
    frame.close();
    ++s.frames;
    QSaveFile meta(QDir(s.directory).filePath("ready.json"));
    require(meta.open(QIODevice::WriteOnly), "Open frame metadata");
    meta.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    require(meta.write(QJsonDocument(report()).toJson()) > 0 && meta.commit(),
            "Publish frame metadata");
}

QJsonObject DrmWriteback::report() const
{
    const auto& s = *impl_;
    return {{"width", int(s.width)},
            {"height", int(s.height)},
            {"format", "ARGB8888"},
            {"frames", qint64(s.frames.load())},
            {"connector", int(s.connector)},
            {"remote_cpu_copy", true},
            {"local_video_rga", false}};
}
} // namespace rkrobot
#else
namespace rkrobot
{
struct DrmWriteback::Impl
{
};

DrmWriteback::DrmWriteback(int, unsigned, QString)
{
    throw std::runtime_error("K7 writeback only");
}

DrmWriteback::~DrmWriteback() = default;

void DrmWriteback::capture()
{
}

void DrmWriteback::publish()
{
}

QJsonObject DrmWriteback::report() const
{
    return {};
}
} // namespace rkrobot
#endif
