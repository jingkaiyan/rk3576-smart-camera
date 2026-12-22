#include <gst/gst.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>

#include <linux/dma-heap.h>
#include <linux/dma-buf.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstdio>
#include <cassert>
#include <cstring>
#include <vector>
#include <time.h>
#include <jpeglib.h>

struct Buf
{
    int fd;
    int size;
    unsigned char* p;

    Buf(int len)
        : size(len)
    {
        int h = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
        dma_heap_allocation_data a{};
        a.len = len;
        a.fd_flags = O_RDWR | O_CLOEXEC;
        assert(!ioctl(h, DMA_HEAP_IOCTL_ALLOC, &a));
        close(h);
        fd = a.fd;
        p = (unsigned char*)mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        assert(p != MAP_FAILED);
    }

    void sync(unsigned flags)
    {
        dma_buf_sync s{};
        s.flags = flags | DMA_BUF_SYNC_RW;
        assert(!ioctl(fd, DMA_BUF_IOCTL_SYNC, &s));
    }

    ~Buf()
    {
        munmap(p, size);
        close(fd);
    }
};

constexpr int w = 3840, h = 2160;

void fill(Buf& a, int W, int H)
{
    a.sync(DMA_BUF_SYNC_START);
    int colors[][3] = {{0, 128, 128},
                       {255, 128, 128},
                       {128, 128, 128},
                       {100, 95, 190},
                       {60, 205, 108},
                       {200, 56, 94}};
    for (int i = 0; i < 6; i++)
    {
        for (int y = 0; y < H; y++)
        {
            memset(a.p + y * W + i * W / 6, colors[i][0], W / 6);
        }
        for (int y = 0; y < H / 2; y++)
        {
            for (int x = 0; x < W / 6; x += 2)
            {
                auto d = a.p + (H + y) * W + i * W / 6 + x;
                d[0] = colors[i][1];
                d[1] = colors[i][2];
            }
        }
    }
    a.sync(DMA_BUF_SYNC_END);
}

void printrow(unsigned char* d, int W)
{
    for (int i = 0; i < 6; i++)
    {
        auto p = d + 3 * (i * W / 6 + W / 12);
        printf(" %d,%d,%d", p[0], p[1], p[2]);
    }
    puts("");
}

#include "snapshot_encoder.hpp"
#include "dma_color.hpp"
#include "object_detection.hpp"
using namespace rkrobot;

void verify(unsigned char* row, int width)
{
    const int ref[][3] = {
        {0, 0, 0}, {255, 255, 255}, {128, 128, 128}, {196, 76, 39}, {27, 53, 202}, {146, 228, 66}};
    for (int i = 0; i < 6; i++)
    {
        for (int k = 0; k < 3; k++)
        {
            assert(std::abs(int(row[3 * (i * width / 6 + width / 12) + k]) - ref[i][k]) <= 4);
        }
    }
}

int main()
{
    setbuf(stdout, nullptr);
    gst_init(nullptr, nullptr);
    Buf a(w * h * 3 / 2);
    fill(a, w, h);
    auto* alloc = gst_dmabuf_allocator_new();
    auto* b = gst_buffer_new();
    gst_buffer_append_memory(b, gst_dmabuf_allocator_alloc(alloc, dup(a.fd), a.size));
    gst_object_unref(alloc);
    GstVideoInfo info{};
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, w, h);
    info.colorimetry.matrix = GST_VIDEO_COLOR_MATRIX_BT709;
    info.colorimetry.range = GST_VIDEO_COLOR_RANGE_0_255;
    {
        DmaColor check;
        auto invalid = info;
        invalid.colorimetry.range = GST_VIDEO_COLOR_RANGE_16_235;
        assert(!check.process(b, invalid) && !check.jpeg_input());
        invalid = info;
        invalid.stride[1] += 16;
        assert(!check.process(b, invalid));
    }
    for (auto core : {DetectionCores::Core0, DetectionCores::Core1})
    {
        ObjectDetector m("/opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn", core);
        m.bind_rgb_input();
        auto t = m.bound_rgb_input();
        int bytes = 384 * 384 * 3;
        printf("fd=%d\n", m.bound_fd());
        assert(m.bound_fd() >= 0);
        memset(t, 0, bytes);
        m.sync_bound(true);
        DmaColor r(m.bound_fd());
        for (int j = 0; j < 3; j++)
        {
            auto start = g_get_monotonic_time();
            assert(r.process(b, info));
            m.sync_bound(false);
            verify(t + 192 * 384 * 3, 384);
            assert(t[10] == 0 && t[bytes - 1] == 0);
            printf("time %ld us border=%d", long(g_get_monotonic_time() - start), t[10]);
            printrow(t + 192 * 384 * 3, 384);
            m.infer(t, bytes, 16.f / 9);
        }
    }
    auto* caps = gst_caps_from_string(
        "video/x-raw,format=NV12,width=3840,height=2160,framerate=60/1,colorimetry=1:3:5:1");
    for (int j = 0; j < 12; j++)
    {
        auto start = g_get_monotonic_time();
        auto c = clock();
        bool hw = false;
        auto* s = encode_snapshot(gst_sample_new(b, caps, nullptr, nullptr), hw, j % 2);
        assert(s && hw == bool(j % 2));
        printf("jpeg hw=%d time=%ld cpu=%ld ",
               int(hw),
               long(g_get_monotonic_time() - start),
               long(clock() - c));
        GstMapInfo map{};
        auto* out = gst_sample_get_buffer(s);
        assert(gst_buffer_map(out, &map, GST_MAP_READ));
        jpeg_decompress_struct dec{};
        jpeg_error_mgr err;
        dec.err = jpeg_std_error(&err);
        jpeg_create_decompress(&dec);
        jpeg_mem_src(&dec, map.data, map.size);
        jpeg_read_header(&dec, TRUE);
        jpeg_start_decompress(&dec);
        assert(dec.output_width == w && dec.output_height == h && dec.output_components == 3);
        printf("%ux%u %zu", dec.output_width, dec.output_height, map.size);
        std::vector<unsigned char> row(w * 3);
        unsigned char* ptr = row.data();
        while (dec.output_scanline < dec.output_height)
        {
            jpeg_read_scanlines(&dec, &ptr, 1);
            if (dec.output_scanline == 100)
            {
                printrow(ptr, w);
                verify(ptr, w);
            }
        }
        jpeg_finish_decompress(&dec);
        jpeg_destroy_decompress(&dec);
        gst_buffer_unmap(out, &map);
        gst_sample_unref(s);
    }
    gst_caps_unref(caps);
    gst_buffer_unref(b);
}
