#include "camera_capture.hpp"
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <future>
#include <fcntl.h>
#include <iostream>
#include <linux/videodev2.h>
#include <mutex>
#include <optional>
#include <set>
#include <sys/mman.h>

#define CHECK(x)                                                                                   \
    do                                                                                             \
    {                                                                                              \
        if (!(x))                                                                                  \
            throw std::runtime_error("check failed: " #x);                                         \
    } while (false)

namespace
{
class Fake final : public rkvision::VideoIo
{
  public:
    bool multi = true, malformed = false, block = false, timeout = false, exp_fail = false;
    bool queue_fail = false, streamon_fail = false, streamoff_fail = false;
    bool reject_stale_layout = false;
    int map_fail_at = -1, map_calls = 0, mapped = 0, queued = 0, off = 0;
    std::set<int> descriptors;
    std::deque<unsigned> ready;
    std::mutex mutex;
    std::condition_variable cv;
    bool waiting = false, woken = false;
    unsigned sequence = 0;
    unsigned granted_buffers = 2;
    unsigned opens = 0;
    bool cache_hints = true;
    std::vector<unsigned> queue_flags, export_flags;

    int open_device(const std::string&) override
    {
        ++opens;
        descriptors.insert(10);
        return 10;
    }

    int make_wakeup() override
    {
        descriptors.insert(11);
        return 11;
    }

    int control(int, unsigned long op, void* arg) override
    {
        if (op == VIDIOC_QUERYCAP)
        {
            auto& c = *static_cast<v4l2_capability*>(arg);
            c.capabilities = V4L2_CAP_DEVICE_CAPS;
            c.device_caps = V4L2_CAP_STREAMING
                            | (multi ? V4L2_CAP_VIDEO_CAPTURE_MPLANE : V4L2_CAP_VIDEO_CAPTURE);
            std::memcpy(c.driver, "fake", 5);
            return 0;
        }
        if (op == VIDIOC_G_FMT || op == VIDIOC_S_FMT)
        {
            auto& f = *static_cast<v4l2_format*>(arg);
            if (op == VIDIOC_S_FMT && reject_stale_layout)
            {
                const bool stale = multi ? f.fmt.pix_mp.plane_fmt[0].bytesperline
                                               || f.fmt.pix_mp.plane_fmt[0].sizeimage
                                         : f.fmt.pix.bytesperline || f.fmt.pix.sizeimage;
                if (stale)
                {
                    errno = EINVAL;
                    return -1;
                }
            }
            if (multi)
            {
                auto& p = f.fmt.pix_mp;
                p.width = 640;
                p.height = 480;
                p.pixelformat = V4L2_PIX_FMT_NV12M;
                p.num_planes = 2;
                p.plane_fmt[0].bytesperline = p.plane_fmt[1].bytesperline = 640;
                p.plane_fmt[0].sizeimage = 640 * 480;
                p.plane_fmt[1].sizeimage = 640 * 240;
            }
            else
            {
                f.fmt.pix.width = 640;
                f.fmt.pix.height = 480;
                f.fmt.pix.pixelformat = V4L2_PIX_FMT_NV12;
                f.fmt.pix.bytesperline = 640;
                f.fmt.pix.sizeimage = 640 * 720;
            }
            return 0;
        }
        if (op == VIDIOC_ENUM_FMT)
        {
            auto& d = *static_cast<v4l2_fmtdesc*>(arg);
            if (d.index)
            {
                errno = EINVAL;
                return -1;
            }
            d.pixelformat = multi ? V4L2_PIX_FMT_NV12M : V4L2_PIX_FMT_NV12;
            return 0;
        }
        if (op == VIDIOC_REQBUFS)
        {
            static_cast<v4l2_requestbuffers*>(arg)->count = granted_buffers;
            static_cast<v4l2_requestbuffers*>(arg)->capabilities = cache_hints ? (1u << 6) : 0;
            ready.clear();
            return 0;
        }
        if (op == VIDIOC_QUERYBUF)
        {
            auto& b = *static_cast<v4l2_buffer*>(arg);
            if (multi)
            {
                b.length = 2;
                for (unsigned p = 0; p < 2; ++p)
                {
                    b.m.planes[p].length = 640 * (p ? 240 : 480);
                    b.m.planes[p].m.mem_offset = b.index * 1000000 + p * 500000;
                }
            }
            else
            {
                b.length = 640 * 720;
                b.m.offset = b.index * 1000000;
            }
            return 0;
        }
        if (op == VIDIOC_QBUF)
        {
            if (queue_fail)
            {
                errno = EIO;
                return -1;
            }
            queue_flags.push_back(static_cast<v4l2_buffer*>(arg)->flags);
            ++queued;
            ready.push_back(static_cast<v4l2_buffer*>(arg)->index);
            return 0;
        }
        if (op == VIDIOC_DQBUF)
        {
            if (ready.empty())
            {
                errno = EAGAIN;
                return -1;
            }
            auto& b = *static_cast<v4l2_buffer*>(arg);
            b.index = ready.front();
            ready.pop_front();
            b.sequence = sequence++;
            b.flags = V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC | V4L2_BUF_FLAG_ERROR;
            b.timestamp.tv_sec = 1;
            b.timestamp.tv_usec = b.sequence * 33333;
            if (multi)
            {
                b.length = 2;
                for (unsigned p = 0; p < 2; ++p)
                {
                    b.m.planes[p].bytesused = 640 * (p ? 240 : 480);
                    b.m.planes[p].data_offset = 16;
                }
                if (malformed)
                {
                    b.m.planes[0].bytesused = 9999999;
                }
            }
            else
            {
                b.bytesused = malformed ? 9999999 : 640 * 720;
            }
            return 0;
        }
        if (op == VIDIOC_EXPBUF)
        {
            if (exp_fail)
            {
                errno = EINVAL;
                return -1;
            }
            auto& e = *static_cast<v4l2_exportbuffer*>(arg);
            export_flags.push_back(e.flags);
            e.fd = 100 + e.index * 2 + e.plane;
            descriptors.insert(e.fd);
            return 0;
        }
        if (op == VIDIOC_STREAMOFF)
        {
            ++off;
            if (streamoff_fail)
            {
                errno = EIO;
                return -1;
            }
            return 0;
        }
        if (op == VIDIOC_STREAMON)
        {
            if (streamon_fail)
            {
                errno = EIO;
                return -1;
            }
            return 0;
        }
        errno = EINVAL;
        return -1;
    }

    void* map(int, std::size_t length, unsigned long) override
    {
        if (map_calls++ == map_fail_at)
        {
            errno = ENOMEM;
            return MAP_FAILED;
        }
        ++mapped;
        return new std::byte[length]{};
    }

    void unmap(void* address, std::size_t) noexcept override
    {
        --mapped;
        delete[] static_cast<std::byte*>(address);
    }

    void close_fd(int fd) noexcept override
    {
        descriptors.erase(fd);
    }

    void wake(int) noexcept override
    {
        std::lock_guard<std::mutex> guard(mutex);
        woken = true;
        cv.notify_all();
    }

    rkvision::WaitResult wait(int, int, int ms) override
    {
        if (timeout)
        {
            return rkvision::WaitResult::Timeout;
        }
        if (!block)
        {
            return rkvision::WaitResult::Ready;
        }
        std::unique_lock<std::mutex> lock(mutex);
        waiting = true;
        cv.notify_all();
        cv.wait_for(lock,
                    std::chrono::milliseconds(ms),
                    [&]
                    {
                        return woken;
                    });
        return woken ? rkvision::WaitResult::Cancelled : rkvision::WaitResult::Timeout;
    }
};

rkvision::CaptureConfig config()
{
    rkvision::CaptureConfig c;
    c.device = "fake";
    c.buffers = 2;
    return c;
}

template <class Exception, class Fn> void throws(Fn fn)
{
    bool caught = false;
    try
    {
        fn();
    }
    catch (const Exception&)
    {
        caught = true;
    }
    CHECK(caught);
}

void lifecycle(bool multi)
{
    auto io = std::make_shared<Fake>();
    io->multi = multi;
    auto c = config();
    c.export_dmabuf = true;
    auto camera = rkvision::CameraSession::start(c, io);
    CHECK(camera->buffer_count() == 2);
    CHECK(camera->pool_stats().buffers == 2);
    CHECK(camera->pool_stats().leased == 0);
    CHECK(camera->pool_stats().peak_leased == 0);
    CHECK(io->queued == 2);
    std::uint64_t generation;
    {
        auto frame = camera->next(20);
        generation = frame.info().generation;
        CHECK(frame.planes().size() == (multi ? 2 : 1));
        CHECK(frame.planes()[0].dma_fd >= 100);
        CHECK(frame.planes()[0].bytes == static_cast<unsigned>(multi ? 640 * 480 - 16 : 640 * 720));
        CHECK(frame.info().flags & V4L2_BUF_FLAG_ERROR);
        CHECK(camera->pool_stats().leased == 1);
        {
            auto second = camera->next(20);
            CHECK(camera->pool_stats().leased == 2);
            CHECK(camera->pool_stats().peak_leased == 2);
        }
        CHECK(camera->pool_stats().leased == 1);
        auto moved = std::move(frame);
        CHECK(camera->pool_stats().leased == 1);
        throws<rkvision::CameraError>(
            [&]
            {
                frame.info();
            });
        CHECK(io->queued == 3);
    }
    CHECK(io->queued == 4);
    CHECK(camera->pool_stats().leased == 0);
    std::optional<rkvision::Frame> held(camera->next(20));
    camera->stop();
    camera->stop();
    CHECK(io->off == 1);
    throws<rkvision::CaptureCancelled>(
        [&]
        {
            camera->next(1);
        });
    camera.reset();
    CHECK(io->mapped > 0);
    CHECK(!io->descriptors.empty());
    CHECK(held->planes()[0].data != nullptr);
    held.reset();
    CHECK(io->mapped == 0);
    CHECK(io->descriptors.empty());
    CHECK(io->queued == 4);
    auto again = rkvision::CameraSession::start(c, io);
    CHECK(again->next(20).info().generation > generation);
}

void device_only(bool multi)
{
    auto io = std::make_shared<Fake>();
    io->multi = multi;
    io->map_fail_at = 0; // This path must never invoke mmap.
    auto c = config();
    c.export_dmabuf = true;
    c.map_cpu = false;
    auto camera = rkvision::CameraSession::start(c, io);
    std::optional<rkvision::Frame> held(camera->next(20));
    for (const auto& plane : held->planes())
    {
        CHECK(plane.data == nullptr && plane.mapped_size == 0);
        CHECK(plane.bytes > 0 && plane.dma_fd >= 100);
    }
    CHECK(io->map_calls == 0 && io->mapped == 0);
    camera->stop();
    camera.reset();
    CHECK(!io->descriptors.empty()); // Lease still owns the exported FDs.
    held.reset();
    CHECK(io->descriptors.empty() && io->queued == 2);

    io = std::make_shared<Fake>();
    c.export_dmabuf = false;
    throws<rkvision::CameraError>(
        [&]
        {
            rkvision::CameraSession::start(c, io);
        });
    CHECK(io->opens == 0);
    c.export_dmabuf = true;
    io->exp_fail = true;
    throws<rkvision::CameraError>(
        [&]
        {
            rkvision::CameraSession::start(c, io);
        });
    CHECK(io->map_calls == 0 && io->descriptors.empty());

    io = std::make_shared<Fake>();
    io->malformed = true;
    camera = rkvision::CameraSession::start(c, io);
    throws<rkvision::CameraError>(
        [&]
        {
            camera->next(20);
        });
    CHECK(io->queued == 2 && io->off == 1); // Bad ownership stops the pool.
}

void failures()
{
    for (int fail = 0; fail < 4; ++fail)
    {
        auto io = std::make_shared<Fake>();
        io->map_fail_at = fail;
        throws<rkvision::CameraError>(
            [&]
            {
                rkvision::CameraSession::start(config(), io);
            });
        CHECK(io->mapped == 0);
        CHECK(io->descriptors.empty());
    }
    auto io = std::make_shared<Fake>();
    io->exp_fail = true;
    auto c = config();
    c.export_dmabuf = true;
    throws<rkvision::CameraError>(
        [&]
        {
            rkvision::CameraSession::start(c, io);
        });
    CHECK(io->mapped == 0);
    CHECK(io->descriptors.empty());
    io = std::make_shared<Fake>();
    io->malformed = true;
    {
        auto camera = rkvision::CameraSession::start(config(), io);
        throws<rkvision::CameraError>(
            [&]
            {
                camera->next(1);
            });
        CHECK(io->off == 1);
        throws<rkvision::CameraError>(
            [&]
            {
                camera->next(1);
            });
    }
    CHECK(io->mapped == 0);
    CHECK(io->descriptors.empty());
    io = std::make_shared<Fake>();
    io->timeout = true;
    auto camera = rkvision::CameraSession::start(config(), io);
    throws<rkvision::CaptureTimeout>(
        [&]
        {
            camera->next(1);
        });
}

void concurrent_stop()
{
    auto io = std::make_shared<Fake>();
    io->block = true;
    auto camera = rkvision::CameraSession::start(config(), io);
    auto worker = std::async(std::launch::async,
                             [&]
                             {
                                 throws<rkvision::CaptureCancelled>(
                                     [&]
                                     {
                                         camera->next(2000);
                                     });
                             });
    {
        std::unique_lock<std::mutex> lock(io->mutex);
        CHECK(io->cv.wait_for(lock,
                              std::chrono::seconds(1),
                              [&]
                              {
                                  return io->waiting;
                              }));
    }
    throws<rkvision::CameraError>(
        [&]
        {
            camera->next(1);
        });
    camera->stop();
    CHECK(worker.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
    worker.get();
}

void buffer_budget()
{
    for (const unsigned requested_count : {1u, rkvision::kMaxCaptureBuffers + 1})
    {
        auto io = std::make_shared<Fake>();
        auto requested = config();
        requested.buffers = requested_count;
        throws<rkvision::CameraError>(
            [&]
            {
                rkvision::CameraSession::start(requested, io);
            });
        CHECK(io->opens == 0);
    }
    for (const bool multi : {false, true})
    {
        auto io = std::make_shared<Fake>();
        io->multi = multi;
        io->granted_buffers = rkvision::kMaxCaptureBuffers;
        auto requested = config();
        requested.buffers = rkvision::kMaxCaptureBuffers;
        {
            auto camera = rkvision::CameraSession::start(requested, io);
            CHECK(camera->buffer_count() == rkvision::kMaxCaptureBuffers);
            auto frame = camera->next(10);
        }
        CHECK(io->mapped == 0 && io->descriptors.empty());
    }
    auto io = std::make_shared<Fake>();
    io->granted_buffers = rkvision::kMaxCaptureBuffers + 1;
    throws<rkvision::CameraError>(
        [&]
        {
            rkvision::CameraSession::start(config(), io);
        });
    CHECK(io->map_calls == 0);
    CHECK(io->descriptors.empty());
}

void queue_and_stream_failures()
{
    for (int fail = 0; fail < 2; ++fail)
    {
        auto io = std::make_shared<Fake>();
        io->queue_fail = fail == 0;
        io->streamon_fail = fail == 1;
        throws<rkvision::CameraError>(
            [&]
            {
                rkvision::CameraSession::start(config(), io);
            });
        CHECK(io->mapped == 0);
        CHECK(io->descriptors.empty());
    }
    auto io = std::make_shared<Fake>();
    {
        auto camera = rkvision::CameraSession::start(config(), io);
        {
            auto frame = camera->next(10);
            io->queue_fail = true;
        }
        CHECK(io->off == 1);
        throws<rkvision::CameraError>(
            [&]
            {
                camera->next(10);
            });
    }
    CHECK(io->mapped == 0);
    CHECK(io->descriptors.empty());
    io = std::make_shared<Fake>();
    io->streamoff_fail = true;
    {
        auto camera = rkvision::CameraSession::start(config(), io);
        camera->stop();
    }
    CHECK(io->off == 1);
    CHECK(io->mapped == 0);
    CHECK(io->descriptors.empty());
}
} // namespace

void read_only_cache_contract()
{
    for (const bool multi : {false, true}) {
        auto io = std::make_shared<Fake>();
        io->multi = multi;
        auto c = config();
        c.export_dmabuf = true;
        c.map_cpu = false;
        c.read_only_consumers = true;
        {
            auto camera = rkvision::CameraSession::start(c, io);
            for (const auto flags : io->queue_flags) CHECK(flags == 0);
            for (const auto flags : io->export_flags) CHECK((flags & O_ACCMODE) == O_RDONLY);
            { auto frame = camera->next(100); }
            CHECK(io->queue_flags.back() == V4L2_BUF_FLAG_NO_CACHE_CLEAN);
        }
        CHECK(io->descriptors.empty());
        io->cache_hints = false;
        bool rejected = false;
        try { auto camera = rkvision::CameraSession::start(c, io); }
        catch (const rkvision::CameraError&) { rejected = true; }
        CHECK(rejected && io->descriptors.empty());
        c.map_cpu = true;
        rejected = false;
        try { auto camera = rkvision::CameraSession::start(c, io); }
        catch (const rkvision::CameraError&) { rejected = true; }
        CHECK(rejected);
    }
}

int main()
{
    try
    {
        // A device may reject an old buffer layout for a newly requested
        // geometry. Verify both V4L2 APIs negotiate it rather than inheriting it.
        for (const bool multi : {false, true})
        {
            auto io = std::make_shared<Fake>();
            io->multi = multi;
            io->reject_stale_layout = true;
            auto requested = config();
            requested.width = 1280;
            requested.height = 720;
            {
                auto camera = rkvision::CameraSession::start(requested, io);
            }
            CHECK(io->mapped == 0 && io->descriptors.empty());
        }
        for (const bool multi : {false, true})
        {
            auto io = std::make_shared<Fake>();
            io->multi = multi;
            auto requested = config();
            requested.color_metadata = rkvision::CaptureColorMetadata{V4L2_COLORSPACE_SRGB,
                                                                      V4L2_XFER_FUNC_709,
                                                                      V4L2_YCBCR_ENC_709,
                                                                      V4L2_QUANTIZATION_FULL_RANGE};
            auto camera = rkvision::CameraSession::start(requested, io);
            const auto& actual = camera->device().current;
            CHECK(actual.colorspace == V4L2_COLORSPACE_SRGB);
            CHECK(actual.transfer_function == V4L2_XFER_FUNC_709);
            CHECK(actual.ycbcr_encoding == V4L2_YCBCR_ENC_709);
            CHECK(actual.quantization == V4L2_QUANTIZATION_FULL_RANGE);
        }
        read_only_cache_contract();
        lifecycle(true);
        lifecycle(false);
        device_only(true);
        device_only(false);
        failures();
        concurrent_stop();
        queue_and_stream_failures();
        buffer_budget();
        CHECK(rkvision::fourcc_string(rkvision::parse_fourcc("NV12")) == "NV12");
        std::cout << "PASS: single/mplane, lease lifetime, EXPBUF, partial failure, timeout, "
                     "malformed payload, concurrent stop\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
