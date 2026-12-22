#include "camera_capture.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <mutex>
#include <sys/mman.h>

namespace rkvision
{
namespace
{
std::atomic<std::uint64_t> generations{0};

std::string error(const char* name)
{
    return std::string(name) + ": " + std::strerror(errno);
}

void checked(VideoIo& io, int fd, unsigned long op, void* arg, const char* name)
{
    if (io.control(fd, op, arg) < 0)
    {
        throw CameraError(error(name));
    }
}

std::string text(const __u8* value, std::size_t size)
{
    return std::string(reinterpret_cast<const char*>(value),
                       strnlen(reinterpret_cast<const char*>(value), size));
}

v4l2_buf_type type(BufferApi api)
{
    return api == BufferApi::MultiPlanar ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                                         : V4L2_BUF_TYPE_VIDEO_CAPTURE;
}

Format format(const v4l2_format& f, BufferApi api)
{
    Format result;
    if (api == BufferApi::MultiPlanar)
    {
        const auto& p = f.fmt.pix_mp;
        if (!p.num_planes || p.num_planes > VIDEO_MAX_PLANES)
        {
            throw CameraError("invalid negotiated plane count");
        }
        result.width = p.width;
        result.height = p.height;
        result.fourcc = p.pixelformat;
        result.field = p.field;
        result.colorspace = p.colorspace;
        result.ycbcr_encoding = p.ycbcr_enc;
        result.quantization = p.quantization;
        result.transfer_function = p.xfer_func;
        for (unsigned i = 0; i < p.num_planes; ++i)
        {
            result.strides.push_back(p.plane_fmt[i].bytesperline);
            result.image_sizes.push_back(p.plane_fmt[i].sizeimage);
        }
    }
    else
    {
        const auto& p = f.fmt.pix;
        result.width = p.width;
        result.height = p.height;
        result.fourcc = p.pixelformat;
        result.field = p.field;
        result.colorspace = p.colorspace;
        result.ycbcr_encoding = p.ycbcr_enc;
        result.quantization = p.quantization;
        result.transfer_function = p.xfer_func;
        result.strides.push_back(p.bytesperline);
        result.image_sizes.push_back(p.sizeimage);
    }
    if (!result.width || !result.height)
    {
        throw CameraError("empty negotiated image");
    }
    return result;
}

DeviceInfo inspect(VideoIo& io, int fd, const std::string& path, BufferApi api)
{
    v4l2_capability cap{};
    checked(io, fd, VIDIOC_QUERYCAP, &cap, "VIDIOC_QUERYCAP");
    const auto caps = cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
    if (api == BufferApi::Auto)
    {
        if (caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE)
        {
            api = BufferApi::MultiPlanar;
        }
        else if (caps & V4L2_CAP_VIDEO_CAPTURE)
        {
            api = BufferApi::SinglePlanar;
        }
        else
        {
            throw CameraError("device is not a video capture node");
        }
    }
    const auto required =
        api == BufferApi::MultiPlanar ? V4L2_CAP_VIDEO_CAPTURE_MPLANE : V4L2_CAP_VIDEO_CAPTURE;
    if (!(caps & required) || !(caps & V4L2_CAP_STREAMING))
    {
        throw CameraError("requested capture API or streaming is unsupported");
    }
    DeviceInfo result;
    result.path = path;
    result.driver = text(cap.driver, sizeof cap.driver);
    result.card = text(cap.card, sizeof cap.card);
    result.bus = text(cap.bus_info, sizeof cap.bus_info);
    result.capabilities = caps;
    result.api = api;
    v4l2_format f{};
    f.type = type(api);
    checked(io, fd, VIDIOC_G_FMT, &f, "VIDIOC_G_FMT");
    result.current = format(f, api);
    for (unsigned i = 0; i < 256; ++i)
    {
        v4l2_fmtdesc desc{};
        desc.index = i;
        desc.type = type(api);
        if (io.control(fd, VIDIOC_ENUM_FMT, &desc) < 0)
        {
            if (errno == EINVAL)
            {
                break;
            }
            throw CameraError(error("VIDIOC_ENUM_FMT"));
        }
        result.formats.push_back(desc.pixelformat);
    }
    return result;
}
} // namespace

namespace detail
{
struct Mapping
{
    void* address = MAP_FAILED;
    std::size_t length = 0;
    int dma_fd = -1;
};

struct Buffer
{
    std::vector<Mapping> planes;
    bool leased = false;
};

struct State
{
    std::shared_ptr<VideoIo> io;
    int fd = -1, wake_fd = -1;
    DeviceInfo info;
    std::vector<Buffer> buffers;
    std::uint32_t leased_count{}, peak_leased{};
    std::mutex mutex;
    std::atomic_flag reading = ATOMIC_FLAG_INIT;
    bool active = false, streaming = false;
    bool read_only_consumers = false;
    std::string fault;
    std::uint64_t generation = ++generations;
    const bool audit = std::getenv("RKROBOT_4K_BUFFER_AUDIT") != nullptr;

    void audit_frame(const char* stage, const FrameInfo& frame)
    {
        if (!audit)
            return;
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
        std::fprintf(stderr, "pool_audit stage=%s gen=%llu slot=%u seq=%u input_us=%lld at_us=%lld\n",
                     stage, static_cast<unsigned long long>(frame.generation), frame.buffer_index,
                     frame.sequence, static_cast<long long>(frame.timestamp_us),
                     static_cast<long long>(us));
    }

    explicit State(std::shared_ptr<VideoIo> backend)
        : io(std::move(backend))
    {
    }

    void off_locked() noexcept
    {
        active = false;
        if (wake_fd >= 0)
        {
            io->wake(wake_fd);
        }
        if (streaming)
        {
            auto t = type(info.api);
            if (io->control(fd, VIDIOC_STREAMOFF, &t) < 0 && fault.empty())
            {
                fault = "STREAMOFF failed";
            }
            streaming = false;
        }
    }

    int queue(unsigned index, bool recycled = false) noexcept
    {
        v4l2_buffer b{};
        std::array<v4l2_plane, VIDEO_MAX_PLANES> planes{};
        b.type = type(info.api);
        b.memory = V4L2_MEMORY_MMAP;
        b.index = index;
        if (recycled && read_only_consumers)
            b.flags |= V4L2_BUF_FLAG_NO_CACHE_CLEAN;
        if (info.api == BufferApi::MultiPlanar)
        {
            b.length = static_cast<__u32>(buffers[index].planes.size());
            b.m.planes = planes.data();
            for (unsigned i = 0; i < b.length; ++i)
            {
                planes[i].length = buffers[index].planes[i].length;
            }
        }
        return io->control(fd, VIDIOC_QBUF, &b);
    }

    void release(const FrameInfo& frame) noexcept
    {
        std::lock_guard<std::mutex> guard(mutex);
        const auto index = frame.buffer_index;
        buffers[index].leased = false;
        --leased_count;
        const bool live = active;
        const int result = live ? queue(index, true) : 0;
        audit_frame(live ? (result < 0 ? "qbuf-error" : "qbuf") : "release-stopped", frame);
        if (result < 0)
        {
            fault = "requeue failed";
            off_locked();
        }
    }

    ~State()
    {
        off_locked();
        // Closing the capture fd also tears down a queue whose STREAMOFF failed.
        // Mappings and exported fds remain valid references until released below.
        if (fd >= 0)
        {
            io->close_fd(fd);
        }
        for (auto& buffer : buffers)
        {
            for (auto& plane : buffer.planes)
            {
                if (plane.address != MAP_FAILED)
                {
                    io->unmap(plane.address, plane.length);
                }
                if (plane.dma_fd >= 0)
                {
                    io->close_fd(plane.dma_fd);
                }
            }
        }
        if (wake_fd >= 0)
        {
            io->close_fd(wake_fd);
        }
    }
};

struct Lease
{
    std::shared_ptr<State> state;
    FrameInfo info;
    std::vector<PlaneView> views;
    bool owns = false;

    ~Lease()
    {
        if (owns)
        {
            state->release(info);
        }
    }
};
} // namespace detail

namespace
{
v4l2_buf_type configure_format(detail::State& state, const CaptureConfig& config)
{
    v4l2_format f{};
    f.type = type(state.info.api);
    checked(*state.io, state.fd, VIDIOC_G_FMT, &f, "VIDIOC_G_FMT");
    if (state.info.api == BufferApi::MultiPlanar)
    {
        if (config.width)
        {
            f.fmt.pix_mp.width = config.width;
        }
        if (config.height)
        {
            f.fmt.pix_mp.height = config.height;
        }
        if (config.fourcc)
        {
            f.fmt.pix_mp.pixelformat = config.fourcc;
        }
    }
    else
    {
        if (config.width)
        {
            f.fmt.pix.width = config.width;
        }
        if (config.height)
        {
            f.fmt.pix.height = config.height;
        }
        if (config.fourcc)
        {
            f.fmt.pix.pixelformat = config.fourcc;
        }
    }
    const auto& old = state.info.current;
    const bool layout_changed = (config.width && config.width != old.width)
                                || (config.height && config.height != old.height)
                                || (config.fourcc && config.fourcc != old.fourcc);
    if (layout_changed)
    {
        // G_FMT contains the previous buffer layout. Keeping its 4K stride
        // in a 1080p S_FMT request asks the driver for padded 1080p buffers.
        // Let the driver negotiate the new format's minimum layout instead.
        if (state.info.api == BufferApi::MultiPlanar)
        {
            for (auto& plane : f.fmt.pix_mp.plane_fmt)
            {
                plane.bytesperline = 0;
                plane.sizeimage = 0;
            }
        }
        else
        {
            f.fmt.pix.bytesperline = 0;
            f.fmt.pix.sizeimage = 0;
        }
    }
    if (config.color_metadata)
    {
        const auto& color = *config.color_metadata;
        if (state.info.api == BufferApi::MultiPlanar)
        {
            f.fmt.pix_mp.colorspace = color.colorspace;
            f.fmt.pix_mp.xfer_func = color.transfer_function;
            f.fmt.pix_mp.ycbcr_enc = color.ycbcr_encoding;
            f.fmt.pix_mp.quantization = color.quantization;
        }
        else
        {
            f.fmt.pix.colorspace = color.colorspace;
            f.fmt.pix.xfer_func = color.transfer_function;
            f.fmt.pix.ycbcr_enc = color.ycbcr_encoding;
            f.fmt.pix.quantization = color.quantization;
        }
    }
    checked(*state.io, state.fd, VIDIOC_S_FMT, &f, "VIDIOC_S_FMT");
    state.info.current = format(f, state.info.api);
    return static_cast<v4l2_buf_type>(f.type);
}

void map_capture_buffer(detail::State& state,
                        unsigned i,
                        v4l2_buf_type buffer_type,
                        const CaptureConfig& config)
{
    v4l2_buffer b{};
    std::array<v4l2_plane, VIDEO_MAX_PLANES> planes{};
    b.type = buffer_type;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = i;
    if (state.info.api == BufferApi::MultiPlanar)
    {
        b.length = VIDEO_MAX_PLANES;
        b.m.planes = planes.data();
    }
    checked(*state.io, state.fd, VIDIOC_QUERYBUF, &b, "VIDIOC_QUERYBUF");
    const unsigned count = state.info.api == BufferApi::MultiPlanar ? b.length : 1;
    if (count != state.info.current.strides.size())
    {
        throw CameraError("buffer plane count differs from format");
    }
    state.buffers[i].planes.resize(count);
    for (unsigned p = 0; p < count; ++p)
    {
        auto& m = state.buffers[i].planes[p];
        m.length = state.info.api == BufferApi::MultiPlanar ? planes[p].length : b.length;
        const auto offset =
            state.info.api == BufferApi::MultiPlanar ? planes[p].m.mem_offset : b.m.offset;
        if (!m.length)
        {
            throw CameraError("zero length mapping");
        }
        if (config.map_cpu)
        {
            m.address = state.io->map(state.fd, m.length, offset);
            if (m.address == MAP_FAILED)
            {
                throw CameraError(error("mmap"));
            }
        }
        if (config.export_dmabuf)
        {
            v4l2_exportbuffer exp{};
            exp.type = buffer_type;
            exp.index = i;
            exp.plane = p;
            exp.flags = O_CLOEXEC | (config.read_only_consumers ? O_RDONLY : O_RDWR);
            checked(*state.io, state.fd, VIDIOC_EXPBUF, &exp, "VIDIOC_EXPBUF");
            m.dma_fd = exp.fd;
        }
    }
    if (state.queue(i) < 0)
    {
        throw CameraError(error("initial VIDIOC_QBUF"));
    }
}

void allocate_capture_buffers(detail::State& state,
                              const CaptureConfig& config,
                              v4l2_buf_type buffer_type)
{
    v4l2_requestbuffers req{};
    req.type = buffer_type;
    req.memory = V4L2_MEMORY_MMAP;
    req.count = config.buffers;
    checked(*state.io, state.fd, VIDIOC_REQBUFS, &req, "VIDIOC_REQBUFS");
    if (req.count < 2 || req.count > kMaxCaptureBuffers)
    {
        throw CameraError("driver returned capture buffer count outside the supported range");
    }
    // V4L2_BUF_CAP_SUPPORTS_MMAP_CACHE_HINTS, absent from the older toolchain headers.
    constexpr unsigned mmap_cache_hints = 1u << 6;
    if (config.read_only_consumers && !(req.capabilities & mmap_cache_hints))
        throw CameraError("capture queue does not support read-only cache hints");
    state.read_only_consumers = config.read_only_consumers;
    state.buffers.resize(req.count);
    for (unsigned index = 0; index < req.count; ++index)
    {
        map_capture_buffer(state, index, buffer_type, config);
    }
}
} // namespace

DeviceInfo inspect_device(const std::string& path, BufferApi api, std::shared_ptr<VideoIo> io)
{
    if (!io)
    {
        throw CameraError("null VideoIo");
    }
    const int fd = io->open_device(path);
    try
    {
        auto result = inspect(*io, fd, path, api);
        io->close_fd(fd);
        return result;
    }
    catch (...)
    {
        io->close_fd(fd);
        throw;
    }
}

std::unique_ptr<CameraSession> CameraSession::start(const CaptureConfig& config,
                                                    std::shared_ptr<VideoIo> io)
{
    if (!io || config.device.empty() || config.buffers < 2 || config.buffers > kMaxCaptureBuffers)
    {
        throw CameraError("device and 2..12 capture buffers are required");
    }
    if (!config.map_cpu && !config.export_dmabuf)
    {
        throw CameraError("device-only capture requires DMA-BUF export");
    }
    if (config.read_only_consumers && (config.map_cpu || !config.export_dmabuf))
        throw CameraError("read-only cache hints require exported, unmapped capture buffers");
    auto s = std::make_shared<detail::State>(std::move(io));
    s->fd = s->io->open_device(config.device);
    s->wake_fd = s->io->make_wakeup();
    s->info = inspect(*s->io, s->fd, config.device, config.api);
    const auto buffer_type = configure_format(*s, config);
    allocate_capture_buffers(*s, config, buffer_type);
    auto t = type(s->info.api);
    checked(*s->io, s->fd, VIDIOC_STREAMON, &t, "VIDIOC_STREAMON");
    s->streaming = s->active = true;
    return std::unique_ptr<CameraSession>(new CameraSession(std::move(s)));
}

CameraSession::CameraSession(std::shared_ptr<detail::State> state)
    : state_(std::move(state))
{
}

CameraSession::~CameraSession()
{
    stop();
}

void CameraSession::stop()
{
    std::lock_guard<std::mutex> guard(state_->mutex);
    state_->off_locked();
}

const DeviceInfo& CameraSession::device() const
{
    return state_->info;
}

std::uint32_t CameraSession::buffer_count() const
{
    return state_->buffers.size();
}

CapturePoolStats CameraSession::pool_stats() const
{
    std::lock_guard<std::mutex> guard(state_->mutex);
    return {static_cast<std::uint32_t>(state_->buffers.size()),
            state_->leased_count,
            state_->peak_leased};
}

Frame CameraSession::next(int timeout_ms)
{
    auto s = state_;
    if (timeout_ms < 0)
    {
        throw CameraError("timeout must be nonnegative");
    }
    if (s->reading.test_and_set())
    {
        throw CameraError("only one next() consumer is allowed");
    }

    struct ReadingGuard
    {
        std::atomic_flag& flag;

        ~ReadingGuard()
        {
            flag.clear();
        }
    } reader{s->reading};

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;)
    {
        {
            std::lock_guard<std::mutex> guard(s->mutex);
            if (!s->fault.empty())
            {
                throw CameraError(s->fault);
            }
            if (!s->active)
            {
                throw CaptureCancelled("capture stopped");
            }
        }
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - std::chrono::steady_clock::now())
                        .count();
        const auto ready =
            s->io->wait(s->fd, s->wake_fd, static_cast<int>(std::max<std::int64_t>(left, 0)));
        if (ready == WaitResult::Cancelled)
        {
            throw CaptureCancelled("capture cancelled");
        }
        if (ready == WaitResult::Timeout)
        {
            throw CaptureTimeout("capture timed out");
        }
        auto lease = std::make_unique<detail::Lease>();
        lease->state = s;
        lease->views.reserve(s->info.current.strides.size());
        std::lock_guard<std::mutex> guard(s->mutex);
        if (!s->active)
        {
            throw CaptureCancelled("capture stopped");
        }
        v4l2_buffer b{};
        std::array<v4l2_plane, VIDEO_MAX_PLANES> planes{};
        b.type = type(s->info.api);
        b.memory = V4L2_MEMORY_MMAP;
        if (s->info.api == BufferApi::MultiPlanar)
        {
            b.m.planes = planes.data();
            b.length = VIDEO_MAX_PLANES;
        }
        if (s->io->control(s->fd, VIDIOC_DQBUF, &b) < 0)
        {
            if (errno == EAGAIN && std::chrono::steady_clock::now() < deadline)
            {
                continue;
            }
            if (errno == EAGAIN)
            {
                throw CaptureTimeout("no buffer before deadline");
            }
            throw CameraError(error("VIDIOC_DQBUF"));
        }
        try
        {
            if (b.index >= s->buffers.size() || s->buffers[b.index].leased)
            {
                throw CameraError("invalid or already leased buffer index");
            }
            const auto& mappings = s->buffers[b.index].planes;
            if (s->info.api == BufferApi::MultiPlanar && b.length != mappings.size())
            {
                throw CameraError("dequeued buffer has unexpected plane count");
            }
            for (unsigned p = 0; p < mappings.size(); ++p)
            {
                const auto used =
                    s->info.api == BufferApi::MultiPlanar ? planes[p].bytesused : b.bytesused;
                const auto offset =
                    s->info.api == BufferApi::MultiPlanar ? planes[p].data_offset : 0;
                const auto& m = mappings[p];
                if (offset > used || used > m.length)
                {
                    throw CameraError("invalid plane payload bounds");
                }
                const bool mapped = m.address != MAP_FAILED;
                const auto* data =
                    mapped ? static_cast<const std::byte*>(m.address) + offset : nullptr;
                lease->views.push_back({data,
                                        used - offset,
                                        mapped ? m.length : 0,
                                        offset,
                                        s->info.current.strides[p],
                                        m.dma_fd});
            }
            lease->info = {s->generation,
                           b.sequence,
                           b.index,
                           static_cast<std::int64_t>(b.timestamp.tv_sec) * 1000000
                               + b.timestamp.tv_usec,
                           b.flags};
            s->buffers[b.index].leased = true;
            ++s->leased_count;
            s->peak_leased = std::max(s->peak_leased, s->leased_count);
            lease->owns = true;
            s->audit_frame("dqbuf", lease->info);
        }
        catch (...)
        {
            // A malformed dequeue is fatal: stop the pool rather than recycle unknown ownership.
            s->fault = "invalid dequeued buffer";
            s->off_locked();
            throw;
        }
        return Frame(std::move(lease));
    }
}

Frame::Frame(std::unique_ptr<detail::Lease> lease)
    : lease_(std::move(lease))
{
}

Frame::~Frame() = default;
Frame::Frame(Frame&&) noexcept = default;
Frame& Frame::operator=(Frame&&) noexcept = default;

const FrameInfo& Frame::info() const
{
    if (!lease_)
    {
        throw CameraError("access to moved-from frame");
    }
    return lease_->info;
}

const std::vector<PlaneView>& Frame::planes() const
{
    if (!lease_)
    {
        throw CameraError("access to moved-from frame");
    }
    return lease_->views;
}

std::uint32_t parse_fourcc(const std::string& value)
{
    if (value.size() != 4)
    {
        throw CameraError("fourcc must have exactly four bytes");
    }
    return v4l2_fourcc(value[0], value[1], value[2], value[3]);
}

std::string fourcc_string(std::uint32_t value)
{
    std::string result(4, ' ');
    for (unsigned i = 0; i < 4; ++i)
    {
        result[i] = static_cast<char>((value >> (i * 8)) & 255);
    }
    return result;
}
} // namespace rkvision
