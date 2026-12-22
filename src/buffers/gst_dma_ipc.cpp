#include "rkcam_trace.hpp"
#include "dma_frame_ipc.hpp"
#include <gst/base/gstpushsrc.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace
{
using namespace rkrobot::dmaipc;

struct Client
{
    int socket{-1};
    std::array<int, max_capture_buffer_count> buffers;
    Packet format;
    std::mutex sending;
    std::atomic<bool> failed{false};
    std::atomic<bool> stopping{false}, drained{false};
    std::atomic<guint64> leases{0};

    Client()
    {
        buffers.fill(-1);
    }

    ~Client()
    {
        try
        {
            request_stop();
            while (socket >= 0 && format.generation && !drained && !failed)
            {
                Packet packet;
                int fd = -1;
                if (receive(socket, packet, fd) != Receive::Message)
                {
                    break;
                }
                if (fd >= 0)
                {
                    close(fd);
                }
                if (packet.kind == Kind::Frame)
                {
                    release(packet);
                }
                if (packet.kind == Kind::Stop)
                {
                    drained = true;
                }
            }
        }
        catch (...)
        {
        }
        for (int fd : buffers)
        {
            if (fd >= 0)
            {
                close(fd);
            }
        }
        if (socket >= 0)
        {
            close(socket);
        }
    }

    void request_stop()
    {
        if (socket < 0 || !format.generation || stopping.exchange(true))
        {
            return;
        }
        auto packet = format;
        packet.kind = Kind::Stop;
        packet.slot = 0;
        std::lock_guard<std::mutex> lock(sending);
        rkrobot::dmaipc::send(socket, packet);
    }

    void release(Packet frame) noexcept
    {
        frame.kind = Kind::Release;
        std::lock_guard<std::mutex> lock(sending);
        try
        {
            rkcam::emit(rkcam::AckSend,frame,getpid());
            rkrobot::dmaipc::send(socket, frame);
        }
        catch (...)
        {
            failed = true;
            shutdown(socket, SHUT_RD);
        }
    }
};

struct RemoteLease
{
    std::shared_ptr<Client> client;
    Packet frame;

    ~RemoteLease()
    {
        client->release(frame);
        --client->leases;
    }
};

struct SourceState
{
    std::mutex mutex;
    std::shared_ptr<Client> client;
    std::atomic<bool> cancelled{false};
    std::atomic<guint64> frames{0}, gaps{0}, peak{0};
    bool auxiliary{};
    guint32 previous{};
    guint width{1920}, height{1080}, fps{60};

    std::shared_ptr<Client> acquire()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return client;
    }
};

enum
{
    None,
    Width,
    Height,
    Fps,
    Frames,
    Gaps,
    Pool,
    Peak,
    Wait,
    WaitTotal, Auxiliary
};
} // namespace

typedef struct
{
    GstPushSrc parent;
    SourceState* state;
} GstRkDmaIpc;

typedef struct
{
    GstPushSrcClass parent;
} GstRkDmaIpcClass;
G_DEFINE_TYPE(GstRkDmaIpc, gst_rk_dma_ipc, GST_TYPE_PUSH_SRC)

namespace
{
void set_property(GObject* object, guint id, const GValue* value, GParamSpec*)
{
    auto& s = *reinterpret_cast<GstRkDmaIpc*>(object)->state;
    if (id == Auxiliary) s.auxiliary = g_value_get_boolean(value);
    if (id == Width)
    {
        s.width = g_value_get_uint(value);
    }
    if (id == Height)
    {
        s.height = g_value_get_uint(value);
    }
    if (id == Fps)
    {
        s.fps = g_value_get_uint(value);
    }
}

void get_property(GObject* object, guint id, GValue* value, GParamSpec*)
{
    auto& s = *reinterpret_cast<GstRkDmaIpc*>(object)->state;
    if (id == Width)
    {
        g_value_set_uint(value, s.width);
    }
    else if (id == Height)
    {
        g_value_set_uint(value, s.height);
    }
    else if (id == Fps)
    {
        g_value_set_uint(value, s.fps);
    }
    else
    {
        guint64 counter = 0;
        switch (id)
        {
        case Frames:
            counter = s.frames.load();
            break;
        case Gaps:
            counter = s.gaps.load();
            break;
        case Pool:
            {
                auto client = s.acquire();
                counter = client ? (client->format.slot ? client->format.slot : max_capture_buffer_count) : 0;
            }
            break;
        case Peak:
            counter = s.peak.load();
            break;
        default:
            break; // Physical DQBUF timing belongs to the capture process.
        }
        g_value_set_uint64(value, counter);
    }
}

GstCaps* caps(GstBaseSrc* source, GstCaps* filter)
{
    auto& s = *reinterpret_cast<GstRkDmaIpc*>(source)->state;
    const std::string text =
        "video/x-raw,format=NV12,width=" + std::to_string(s.width)
        + ",height=" + std::to_string(s.height) + ",framerate=" + std::to_string(s.fps)
        + "/1,pixel-aspect-ratio=1/1,interlace-mode=progressive,colorimetry=1:3:5:1";
    auto* result = gst_caps_from_string(text.c_str());
    if (filter)
    {
        auto* intersection = gst_caps_intersect_full(filter, result, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(result);
        result = intersection;
    }
    return result;
}

gboolean start(GstBaseSrc* source)
{
    auto& s = *reinterpret_cast<GstRkDmaIpc*>(source)->state;
    try
    {
        const char* path = g_getenv(s.auxiliary ? "K7_AUX_SOCKET" : "RKROBOT_DMA_SOCKET");
        if (!path || !*path)
        {
            throw std::runtime_error("Missing RKROBOT_DMA_SOCKET");
        }
        auto client = std::make_shared<Client>();
        // Independent owner starts when the first 4K frames arrive.
        for (unsigned retry = 0; ; ++retry) {
            try {
                client->socket = rkrobot::dmaipc::connect(path);
                break;
            } catch (const std::runtime_error&) {
                if (!s.auxiliary || retry >= 80 || s.cancelled.load()) throw;
                g_usleep(25000);
            }
        }
        timeval timeout{3, 0};
        setsockopt(client->socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        Packet hello;
        hello.width = s.width;
        hello.height = s.height;
        hello.fps = s.fps;
        rkrobot::dmaipc::send(client->socket, hello);
        int fd = -1;
        const auto status = receive(client->socket, client->format, fd);
        if (fd >= 0)
        {
            close(fd);
        }
        if (status != Receive::Message || client->format.kind != Kind::Hello
            || !client->format.generation || client->format.width != s.width
            || client->format.height != s.height || client->format.fps != s.fps
            || (client->format.slot && client->format.slot != 8 && client->format.slot != 10 && client->format.slot != 12)
            || client->format.stride != s.width
            || client->format.bytes != s.width * s.height * 3 / 2)
        {
            throw std::runtime_error("DMA capture service geometry mismatch");
        }
        std::lock_guard<std::mutex> lock(s.mutex);
        s.client = std::move(client);
        s.cancelled = false;
        s.frames = s.gaps = s.peak = 0;
        return TRUE;
    }
    catch (const std::exception& error)
    {
        GST_ELEMENT_ERROR(
            source, RESOURCE, OPEN_READ, ("DMA IPC start failed"), ("%s", error.what()));
        return FALSE;
    }
}

gboolean unlock(GstBaseSrc* source)
{
    auto& s = *reinterpret_cast<GstRkDmaIpc*>(source)->state;
    s.cancelled = true;
    if (auto client = s.acquire())
    {
        try
        {
            client->request_stop();
        }
        catch (...)
        {
            client->failed = true;
            shutdown(client->socket, SHUT_RD);
        }
    }
    return TRUE;
}

gboolean stop(GstBaseSrc* source)
{
    unlock(source);
    auto& s = *reinterpret_cast<GstRkDmaIpc*>(source)->state;
    std::lock_guard<std::mutex> lock(s.mutex);
    s.client.reset(); // Memory leases keep the release socket alive until hardware retirement.
    return TRUE;
}

GstFlowReturn create(GstPushSrc* source, GstBuffer** output)
{
    auto& s = *reinterpret_cast<GstRkDmaIpc*>(source)->state;
    auto client = s.acquire();
    if (!client)
    {
        return GST_FLOW_FLUSHING;
    }
    try
    {
        while (!s.cancelled)
        {
            Packet frame;
            int fd = -1;
            const auto result = receive(client->socket, frame, fd);
            if (result != Receive::Message)
            {
                throw std::runtime_error("DMA capture service disconnected or timed out");
            }
            if (frame.generation != client->format.generation || frame.slot >= (client->format.slot ? client->format.slot : max_capture_buffer_count))
            {
                if (fd >= 0)
                {
                    close(fd);
                }
                throw std::runtime_error("DMA IPC stale pool or invalid slot");
            }
            if (frame.kind == Kind::Stop)
            {
                client->drained = true;
                return GST_FLOW_FLUSHING;
            }
            if (frame.kind == Kind::Register)
            {
                struct stat metadata
                {
                };

                if (client->buffers[frame.slot] >= 0 || fstat(fd, &metadata)
                    || metadata.st_size < client->format.bytes)
                {
                    close(fd);
                    throw std::runtime_error("DMA IPC invalid buffer registration");
                }
                client->buffers[frame.slot] = fd;
                continue;
            }
            if (frame.kind != Kind::Frame || client->buffers[frame.slot] < 0 || !frame.token)
            {
                throw std::runtime_error("DMA IPC invalid frame delivery");
            }
            rkcam::emit(rkcam::Receive,frame,getpid());
            auto lease = std::make_unique<RemoteLease>();
            lease->client = client;
            lease->frame = frame;
            const auto held = ++client->leases;
            auto peak = s.peak.load();
            while (peak < held && !s.peak.compare_exchange_weak(peak, held))
            {
            }
            if (s.cancelled)
            {
                continue;
            }
            const auto base = gst_element_get_base_time(GST_ELEMENT(source));
            if (frame.timestamp_ns < base)
            {
                continue;
            }
            int duplicate = fcntl(client->buffers[frame.slot], F_DUPFD_CLOEXEC, 0);
            if (duplicate < 0)
            {
                throw std::runtime_error("DMA IPC cannot retain descriptor");
            }
            auto* allocator = gst_dmabuf_allocator_new();
            auto* memory = gst_dmabuf_allocator_alloc(allocator, duplicate, client->format.bytes);
            gst_object_unref(allocator);
            if (!memory)
            {
                close(duplicate);
                throw std::runtime_error("DMA IPC import failed");
            }
            if (rkcam::endpoint() || g_getenv("K7_FRAME_STATS"))
                gst_mini_object_set_qdata(GST_MINI_OBJECT(memory),
                    g_quark_from_static_string("rk-trace-frame"), &lease->frame, nullptr);
            gst_mini_object_set_qdata(GST_MINI_OBJECT(memory),
                                      g_quark_from_static_string("rk-dma-ipc-lease"),
                                      lease.release(),
                                      [](gpointer data)
                                      {
                                          delete static_cast<RemoteLease*>(data);
                                      });
            auto* buffer = gst_buffer_new();
            gst_buffer_append_memory(buffer, memory);
            gsize offsets[GST_VIDEO_MAX_PLANES]{0, s.width * s.height};
            gint strides[GST_VIDEO_MAX_PLANES]{int(s.width), int(s.width)};
            gst_buffer_add_video_meta_full(buffer,
                                           GST_VIDEO_FRAME_FLAG_NONE,
                                           GST_VIDEO_FORMAT_NV12,
                                           s.width,
                                           s.height,
                                           2,
                                           offsets,
                                           strides);
            GST_BUFFER_PTS(buffer) = frame.timestamp_ns - base;
            GST_BUFFER_DURATION(buffer) = GST_SECOND / s.fps;
            GST_BUFFER_OFFSET(buffer) = frame.sequence;
            if (s.frames++ && frame.sequence - s.previous > 1)
            {
                s.gaps += frame.sequence - s.previous - 1;
            }
            s.previous = frame.sequence;
            *output = buffer;
            return GST_FLOW_OK;
        }
    }
    catch (const std::exception& error)
    {
        if (!s.cancelled)
        {
            GST_ELEMENT_ERROR(
                source, RESOURCE, READ, ("DMA IPC capture failed"), ("%s", error.what()));
        }
    }
    return s.cancelled ? GST_FLOW_FLUSHING : GST_FLOW_ERROR;
}

void finalize(GObject* object)
{
    delete reinterpret_cast<GstRkDmaIpc*>(object)->state;
    G_OBJECT_CLASS(gst_rk_dma_ipc_parent_class)->finalize(object);
}
} // namespace

static void gst_rk_dma_ipc_class_init(GstRkDmaIpcClass* type)
{
    auto* object = G_OBJECT_CLASS(type);
    object->set_property = set_property;
    object->get_property = get_property;
    object->finalize = finalize;
    g_object_class_install_property(object, Auxiliary,
        g_param_spec_boolean("auxiliary", "Auxiliary", "Use isolated ISP selfpath socket", FALSE, G_PARAM_WRITABLE));
    for (auto item :
         {std::pair<guint, const char*>{Width, "width"}, {Height, "height"}, {Fps, "framerate"}})
    {
        g_object_class_install_property(object,
                                        item.first,
                                        g_param_spec_uint(item.second,
                                                          item.second,
                                                          item.second,
                                                          1,
                                                          4096,
                                                          item.first == Width    ? 1920
                                                          : item.first == Height ? 1080
                                                                                 : 60,
                                                          G_PARAM_READWRITE));
    }
    for (auto item : {std::pair<guint, const char*>{Frames, "capture-frames"},
                      {Gaps, "sequence-gaps"},
                      {Pool, "pool-size"},
                      {Peak, "leased-peak"},
                      {Wait, "dequeue-wait-max-us"},
                      {WaitTotal, "dequeue-wait-us"}})
    {
        g_object_class_install_property(
            object,
            item.first,
            g_param_spec_uint64(
                item.second, item.second, item.second, 0, G_MAXUINT64, 0, G_PARAM_READABLE));
    }
    auto* element = GST_ELEMENT_CLASS(type);
    gst_element_class_set_static_metadata(element,
                                          "DMA IPC source",
                                          "Source/Video",
                                          "Cross-process lease-retained NV12",
                                          "RK3576 project");
    auto* c = gst_caps_from_string(
        "video/x-raw,format=NV12,width=(int)[1,4096],height=(int)[1,4096],framerate=(fraction)[1/"
        "1,60/1]");
    gst_element_class_add_pad_template(element,
                                       gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, c));
    gst_caps_unref(c);
    auto* base = GST_BASE_SRC_CLASS(type);
    base->start = start;
    base->stop = stop;
    base->unlock = unlock;
    base->get_caps = caps;
    GST_PUSH_SRC_CLASS(type)->create = create;
}

static void gst_rk_dma_ipc_init(GstRkDmaIpc* self)
{
    self->state = new SourceState;
    gst_base_src_set_live(GST_BASE_SRC(self), TRUE);
    gst_base_src_set_format(GST_BASE_SRC(self), GST_FORMAT_TIME);
}

namespace rkrobot::dmaipc
{
bool register_source()
{
    static const bool registered =
        gst_element_register(nullptr, "rkdmaipcsrc", GST_RANK_NONE, gst_rk_dma_ipc_get_type());
    return registered;
}
} // namespace rkrobot::dmaipc
