#include "dma_color.hpp"
#include <gst/allocators/gstdmabuf.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdexcept>
#if RKROBOT_HAS_RGA
#include <im2d.hpp>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#endif

namespace rkrobot
{
namespace
{
constexpr int W = 3840, H = 2160, full = W * H * 3 / 2;
#if RKROBOT_HAS_RGA
struct Import
{
    rga_buffer_handle_t id{};
    Import() = default;
    Import(const Import&) = delete;
    Import& operator=(const Import&) = delete;

    ~Import()
    {
        if (id)
        {
            releasebuffer_handle(id);
        }
    }
};

struct Fd
{
    int fd{-1};

    ~Fd()
    {
        if (fd >= 0)
        {
            close(fd);
        }
    }
};
#endif
} // namespace

struct DmaColor::Impl
{
#if RKROBOT_HAS_RGA
    Fd storage;
    Import nv, rgb;
#endif
    bool valid = false;
};

DmaColor::DmaColor(int rgb_fd)
    : p(std::make_unique<Impl>())
{
#if RKROBOT_HAS_RGA
    const int bytes = rgb_fd < 0 ? full : 384 * 216 * 3 / 2;
    Fd heap{open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC)};
    dma_heap_allocation_data a{};
    a.len = bytes;
    a.fd_flags = O_RDWR | O_CLOEXEC;
    if (heap.fd < 0 || ioctl(heap.fd, DMA_HEAP_IOCTL_ALLOC, &a))
    {
        throw std::runtime_error("DMA color scratch allocation failed");
    }
    p->storage.fd = a.fd;
    p->nv.id = importbuffer_fd(a.fd, bytes);
    if (rgb_fd >= 0)
    {
        p->rgb.id = importbuffer_fd(rgb_fd, 384 * 384 * 3);
    }
    if (!p->nv.id || (rgb_fd >= 0 && !p->rgb.id))
    {
        throw std::runtime_error("DMA color import failed");
    }
#else
    (void)rgb_fd;
    throw std::runtime_error("No RGA");
#endif
}

DmaColor::~DmaColor() = default;

bool DmaColor::process(GstBuffer* buffer, const GstVideoInfo& info)
{
#if RKROBOT_HAS_RGA
    p->valid = false;
    const bool small = p->rgb.id && (info.width == 640 || info.width == 1280 || info.width == 1920)
                       && info.height * 16 == info.width * 9;
    const int W = small ? info.width : 3840, H = small ? info.height : 2160;
    const unsigned full = W * H * 3 / 2;
    if (!buffer || gst_buffer_n_memory(buffer) != 1
        || GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_NV12 || info.width != W
        || info.height != H || info.colorimetry.matrix != GST_VIDEO_COLOR_MATRIX_BT709
        || info.colorimetry.range != GST_VIDEO_COLOR_RANGE_0_255)
    {
        return false;
    }
    auto* m = gst_buffer_peek_memory(buffer, 0);
    if (!gst_is_dmabuf_memory(m) || m->offset || m->size < full)
    {
        return false;
    }
    auto* meta = gst_buffer_get_video_meta(buffer);
    if (meta
        && (meta->format != GST_VIDEO_FORMAT_NV12 || meta->n_planes != 2 || meta->width != unsigned(W)
            || meta->height != unsigned(H)))
    {
        return false;
    }
    const auto* offset = meta ? meta->offset : info.offset;
    const auto* stride = meta ? meta->stride : info.stride;
    if (offset[0] || offset[1] != unsigned(W * H) || stride[0] != W || stride[1] != W)
    {
        return false;
    }
    Import in;
    in.id = importbuffer_fd(gst_dmabuf_memory_get_fd(m), full);
    if (!in.id)
    {
        return false;
    }
    const int w = p->rgb.id ? 384 : W, h = p->rgb.id ? 216 : H;
    auto src = wrapbuffer_handle_t(in.id, W, H, W, H, RK_FORMAT_YCbCr_420_SP);
    auto tmp = wrapbuffer_handle_t(p->nv.id, w, h, w, h, RK_FORMAT_YCbCr_420_SP);
    // K7 librga rejects 709 full -> RGB full. Use full-range 601 as the
    // common intermediate, at tensor scale for AI, full size for JPEG.
    src.color_space_mode = IM_YUV_BT709_FULL_RANGE;
    tmp.color_space_mode = IM_YUV_BT601_FULL_RANGE;
    if (improcess(src, tmp, {}, {0, 0, W, H}, {0, 0, w, h}, {}, -1, nullptr, nullptr, IM_SYNC)
        != IM_STATUS_SUCCESS)
    {
        return false;
    }
    if (p->rgb.id)
    {
        auto dst = wrapbuffer_handle_t(p->rgb.id, 384, 384, 384, 384, RK_FORMAT_RGB_888);
        tmp.color_space_mode = dst.color_space_mode = IM_YUV_TO_RGB_BT601_FULL;
        if (improcess(tmp, dst, {}, {0, 0, w, h}, {0, 84, w, h}, {}, -1, nullptr, nullptr, IM_SYNC)
            != IM_STATUS_SUCCESS)
        {
            return false;
        }
    }
    p->valid = true;
    return true;
#else
    (void)buffer;
    (void)info;
    return false;
#endif
}

GstBuffer* DmaColor::jpeg_input() const
{
#if RKROBOT_HAS_RGA
    if (!p->valid || p->rgb.id)
    {
        return nullptr;
    }
    int fd = fcntl(p->storage.fd, F_DUPFD_CLOEXEC, 0);
    if (fd < 0)
    {
        return nullptr;
    }
    auto* a = gst_dmabuf_allocator_new();
    auto* mem = gst_dmabuf_allocator_alloc(a, fd, full);
    gst_object_unref(a);
    if (!mem)
    {
        close(fd);
        return nullptr;
    }
    auto* out = gst_buffer_new();
    gst_buffer_append_memory(out, mem);
    gst_buffer_add_video_meta(out, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, W, H);
    return out;
#else
    return nullptr;
#endif
}
} // namespace rkrobot
