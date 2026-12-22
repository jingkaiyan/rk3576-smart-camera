#include "encoded_pool.hpp"
#include <csignal>
#include <arpa/inet.h>

#include <gst/allocators/gstdmabuf.h>
#include <gst/app/gstappsrc.h>
#include <linux/dma-heap.h>
#include <linux/dma-buf.h>
#include <sys/mman.h>
#include <cstring>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <array>
#include "gst_mpp_backend.hpp"
#include "shared_video_encoder.hpp"
#include "shared_video_source.hpp"
#include <gst/gst.h>
#include <chrono>
#include <iostream>
#include <thread>
#include <mutex>
#include <exception>

static volatile std::sig_atomic_t stopped;

static void stop(int)
{
    stopped = 1;
}

struct Samples
{
    uint64_t frames{}, bytes{}, bad_pts{}, gaps{}, keys{}, last{GST_CLOCK_TIME_NONE};

    bool hevc{};
    gint64 start_us{}, first_us{}, last_us{};
    unsigned parameter_sets{};
    bool idr{};
    GstClockTime gap_limit = 25 * GST_MSECOND;

    void add(GstBuffer* b)
    {
        auto pts = GST_BUFFER_PTS(b);
        if (!GST_CLOCK_TIME_IS_VALID(pts))
        {
            ++bad_pts;
        }
        else
        {
            if (last != GST_CLOCK_TIME_NONE)
            {
                if (pts <= last)
                {
                    ++bad_pts;
                }
                else if (pts - last > gap_limit)
                {
                    ++gaps;
                }
            }
            last = pts;
        }
        if (start_us)
        {
            last_us = g_get_monotonic_time() - start_us;
            if (!frames) first_us = last_us;
        }
        ++frames;
        if (hevc && start_us && frames % 600 == 0)
            std::cout << "au=" << frames << " schedule_offset_ms="
                      << last_us / 1000.0 - (frames - 1) * 1000.0 / 60 << std::endl;
        bytes += gst_buffer_get_size(b);
        if (!GST_BUFFER_FLAG_IS_SET(b, GST_BUFFER_FLAG_DELTA_UNIT))
        {
            if (keys == 0)
            {
                guint8 prefix[512];
                const auto n = gst_buffer_extract(b, 0, prefix, sizeof(prefix));
                for (gsize i = 0; i + 6 < n; ++i)
                {
                    if (prefix[i] || prefix[i+1] || prefix[i+2] != 1)
                        continue;
                    if (hevc)
                    {
                        const unsigned type = (prefix[i+3] >> 1) & 63;
                        if (type >= 32 && type <= 34)
                            parameter_sets |= 1u << (type - 32);
                        if (type == 19 || type == 20)
                            idr = true;
                    }
                    else if ((prefix[i+3] & 31) == 7)
                    {
                        std::cout << "sps profile=" << unsigned(prefix[i+4])
                                  << " level=" << unsigned(prefix[i+6]) << std::endl;
                        break;
                    }
                }
            }
            ++keys;
        }
    }
};

// Four immutable test frames with a moving luma pattern, written before submission.
static void fill_pattern(int fd, unsigned phase, size_t size)
{
    auto* pixels = static_cast<unsigned char*>(
        mmap(nullptr, size, PROT_WRITE, MAP_SHARED, fd, 0));
    if (pixels == MAP_FAILED) throw std::runtime_error("DMA mmap");
    dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE};
    if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync))
    {
        munmap(pixels, size);
        throw std::runtime_error("DMA sync start");
    }
    for (unsigned y = 0; y < 2160; ++y)
        for (unsigned x = 0; x < 3840; ++x)
            pixels[y * 3840 + x] = 32 + ((x + phase * 8) / 32 + y / 32) % 2 * 176;
    std::memset(pixels + 3840 * 2160, 128, 3840 * 1080);
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE;
    const int result = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
    munmap(pixels, size);
    if (result) throw std::runtime_error("DMA sync end");
}

int main(int argc, char** argv)
try
{
    using namespace std::chrono;
    if (argc == 2 && std::string(argv[1]) == "--clock")
    {
        for (std::string line; std::getline(std::cin, line);)
            std::cout << g_get_real_time() << std::endl;
        return 0;
    }
    gst_init(&argc, &argv);
    rkrobot::ensure_mpp_color_backend();
    const std::string mode = argc == 2 ? argv[1] : "";
    if (mode == "--check")
    {
        std::cout << rkrobot::mpp_color_backend_path() << std::endl;
        return 0;
    }
    const bool display = mode == "--hevc-display";
    const bool peer = display || mode == "--hevc-peer";
    const bool soak = peer || mode == "--hevc-soak";
    const bool motion = soak || mode == "--hevc-motion";
    const unsigned target = display ? 3000 : soak ? 7200 : motion ? 1800 : 600;
    const bool rtp = motion || mode == "--hevc-rtp";
    const bool hevc = mode == "--hevc-dma" || rtp;
    if (hevc || mode == "--check-hevc")
    {
        for (const auto* name : {"mpph265enc", "h265parse", "rtph265pay", "rtph265depay"})
        {
            auto* factory = gst_element_factory_find(name);
            std::cout << name << "=" << (factory ? "available" : "missing") << std::endl;
            if (!factory)
            {
                if (hevc && !rtp && g_str_has_prefix(name, "rtp")) continue;
                return 1;
            }
            gst_object_unref(factory);
        }
        if (!hevc) return 0;
    }
    const bool verify = mode == "--verify-mp4";
    const bool sub = mode == "--substream";
    if (mode == "--synthetic" || mode == "--dma" || verify || sub || hevc)
    {
        GError* error = nullptr;
        std::string pipeline =
            (mode == "--dma" || hevc)
                ? "appsrc name=src is-live=true format=time block=true max-buffers=3 "
                  "caps=video/x-raw,format=NV12,width=3840,height=2160,framerate=60/1 ! "
                : "videotestsrc is-live=true pattern=black num-buffers=600 ! "
                  "video/x-raw,format=NV12,width=3840,height=2160,framerate=60/1 ! ";
        if (verify)
            pipeline = "filesrc location=a1-sample.mp4 ! qtdemux ! ";
        else if (sub)
            pipeline = "v4l2src io-mode=dmabuf device=/dev/video52 num-buffers=900 ! "
                       "video/x-raw,format=NV12,width=1920,height=1080 ! videorate drop-only=true ! "
                       "video/x-raw,framerate=30/1 ! mpph265enc width=1280 height=720 "
                       "bps=1200000 gop=15 ! ";
        else if (hevc)
        {
            pipeline += "mpph265enc bps=18000000 gop=60 max-reenc=0 max-pending=4 allow-unaligned-vstride=true ! ";
            // Only synthetic motion may leave this probe over the test LAN.
            const char* receiver = mode == "--hevc-motion" ? g_getenv("K7_TEST_RTP_IPV4") : nullptr;
            in_addr target_ip{};
            if (receiver && inet_pton(AF_INET, receiver, &target_ip) != 1)
                throw std::invalid_argument("Invalid test receiver");
            if (peer || receiver)
                pipeline += std::string("tee name=au au. ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 ! "
                            "h265parse ! rtph265pay pt=96 mtu=1200 config-interval=-1 ! ") +
                            ((receiver || display) ? "identity sleep-time=35 ! " : "") +
                            "udpsink host=" + (receiver ? receiver : "127.0.0.1") +
                            " port=19984 sync=false async=false au. ! queue ! ";
            else if (rtp)
                pipeline += "queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 ! h265parse ! rtph265pay mtu=1200 config-interval=-1 ! rtph265depay ! ";
        }
        else
            pipeline += "mpph265enc bps=24000000 gop=30 max-pending=4 "
                        "allow-unaligned-vstride=true ! ";
        pipeline += hevc ? "h265parse ! video/x-h265,alignment=au,stream-format=byte-stream ! "
                         : "h265parse ! video/x-h265,alignment=au,stream-format=byte-stream ! ";
        pipeline +=
                    "fakesink name=out signal-handoffs=true sync=false enable-last-sample=false";
        auto* graph = gst_parse_launch(pipeline.c_str(), &error);
        if (error || !graph)
        {
            throw std::runtime_error(error ? error->message : "missing pipeline");
        }
        auto* out = gst_bin_get_by_name(GST_BIN(graph), "out");
        Samples data;
        data.hevc = hevc;
        if (sub) data.gap_limit = 50 * GST_MSECOND;
        g_signal_connect(out,
                         "handoff",
                         G_CALLBACK(+[](GstElement*, GstBuffer* b, GstPad*, gpointer state)
                                    {
                                        static_cast<Samples*>(state)->add(b);
                                    }),
                         &data);
        auto* bus = gst_element_get_bus(graph);
        // The heap returns zeroed pages. Reuse immutable inputs to isolate MPP from CPU frame
        // generation.
        auto* src = gst_bin_get_by_name(GST_BIN(graph), "src");
        std::array<GstMemory*, 4> pool{};
        if (src)
        {
            auto* allocator = gst_dmabuf_allocator_new();
            int heap = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
            unsigned phase = 0;
            for (auto& mem : pool)
            {
                dma_heap_allocation_data req{};
                req.len = 3840 * 2160 * 3 / 2;
                req.fd_flags = O_RDWR | O_CLOEXEC;
                if (ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &req))
                {
                    throw std::runtime_error("DMA heap allocation failed");
                }
                if (motion) fill_pattern(req.fd, phase++, req.len);
                mem = gst_dmabuf_allocator_alloc(allocator, req.fd, req.len);
                if (!mem)
                {
                    throw std::runtime_error("DMA wrapping failed");
                }
            }
            close(heap);
            gst_object_unref(allocator);
        }
        gint64 submitted_us = 0;
        const auto begin = steady_clock::now();
        data.start_us = g_get_monotonic_time();
        if (mode == "--hevc-motion")
            std::cout << "epoch_us=" << g_get_real_time() << std::endl;
        gst_element_set_state(graph, GST_STATE_PLAYING);
        if (src)
        {
            for (unsigned i = 0; i < target; ++i)
            {
                auto* b = gst_buffer_new();
                gst_buffer_append_memory(b, gst_memory_ref(pool[i % pool.size()]));
                GST_BUFFER_PTS(b) = i * GST_SECOND / 60;
                GST_BUFFER_DURATION(b) = GST_SECOND / 60;
                std::this_thread::sleep_until(begin + nanoseconds(GST_BUFFER_PTS(b)));
                if (gst_app_src_push_buffer(GST_APP_SRC(src), b) != GST_FLOW_OK)
                {
                    break;
                }
            }
            submitted_us = g_get_monotonic_time() - data.start_us;
            gst_app_src_end_of_stream(GST_APP_SRC(src));
            for (auto* mem : pool)
            {
                gst_memory_unref(mem);
            }
            gst_object_unref(src);
        }
        auto* msg = gst_bus_timed_pop_filtered(
            bus, 20 * GST_SECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        const double elapsed = duration<double>(steady_clock::now() - begin).count();
        bool eos = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
        if (msg && !eos)
        {
            gst_message_parse_error(msg, &error, nullptr);
            std::cerr << error->message << std::endl;
            g_clear_error(&error);
        }
        auto* pad = gst_element_get_static_pad(out, "sink");
        auto* caps = gst_pad_get_current_caps(pad);
        int width = 0, height = 0;
        if (caps)
        {
            auto* info = gst_caps_get_structure(caps, 0);
            gst_structure_get_int(info, "width", &width);
            gst_structure_get_int(info, "height", &height);
            gst_caps_unref(caps);
        }
        gst_object_unref(pad);
        std::cout << "size=" << width << "x" << height << std::endl;
        gst_element_set_state(graph, GST_STATE_NULL);
        if (msg)
        {
            gst_message_unref(msg);
        }
        gst_object_unref(bus);
        gst_object_unref(out);
        gst_object_unref(graph);
        std::cout << mode << " seconds=" << elapsed << " au=" << data.frames
                  << " bad=" << data.bad_pts << " gaps=" << data.gaps << " keys=" << data.keys
                  << " bytes=" << data.bytes << std::endl;
        if (src && data.last_us > data.first_us)
            std::cout << "first_ms=" << data.first_us / 1000.0
                      << " submit_end_ms=" << submitted_us / 1000.0
                      << " last_ms=" << data.last_us / 1000.0
                      << " output_fps=" << (data.frames - 1) * 1e6 / (data.last_us - data.first_us)
                      << " drain_ms=" << (data.last_us - submitted_us) / 1000.0 << std::endl;
        if (hevc)
        {
            std::cout << "parameter_sets=" << data.parameter_sets << " idr=" << data.idr << std::endl;
            if (width != 3840 || height != 2160 || data.parameter_sets != 7 || !data.idr)
                return 1;
        }
        if (verify || sub)
        {
            const bool size_ok = sub ? width == 1280 && height == 720 : width == 3840 && height == 2160;
            return eos && size_ok && data.frames >= (sub ? 440u : 850u) && data.keys
                   && !data.bad_pts && !data.gaps ? 0 : 1;
        }
        return eos && data.frames == target && !data.bad_pts && !data.gaps && elapsed < target / 60.0 + 0.2 ? 0 : 1;
    }
    const bool live = mode == "--camera-hevc";
    if ((!live && mode != "--camera") || !g_getenv("RKROBOT_DMA_SOCKET"))
    {
        throw std::runtime_error(
            "Use --check-hevc, --hevc-dma, --hevc-rtp, --hevc-motion, --hevc-soak, --hevc-peer, --hevc-display, --check, --synthetic, --dma, --verify-mp4, --substream or --camera / --camera-hevc with a shared capture socket");
    }
    std::signal(SIGTERM, stop);
    std::signal(SIGINT, stop);
    std::mutex lock;
    Samples samples;
    auto src = std::make_shared<rkrobot::SharedVideoSource>(true, "4k60");
    std::cout << "configured_width=" << src->configured_width() << " caps_width=" << src->snapshot().width << std::endl;
    using Encoder = rkrobot::SharedVideoEncoder;
    samples.hevc = live;
    Encoder enc(src, live ? 18000000 : 24000000, live ? 60 : 30,
                live ? Encoder::Codec::Hevc : Encoder::Codec::Hevc);
    auto release = [](GstElement* pipe) {
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(pipe);
    };
    std::unique_ptr<GstElement, decltype(release)> relay(nullptr, release);
    const char* pool = std::getenv("RKROBOT_AU_POOL");
    std::shared_ptr<rkrobot::EncodedPool> writer;
    std::shared_ptr<void> subscription;
    if (live && pool)
    {
        writer = std::make_shared<rkrobot::EncodedPool>(pool);
        subscription = enc.observe([writer](GstBuffer* au, uint64_t) { writer->publish(au, true); });
    }
    else if (live)
    {
        GError* error = nullptr;
        relay.reset(gst_parse_launch(
            "appsrc name=encoded_camera ! h265parse ! rtph265pay pt=96 mtu=1200 config-interval=-1 ! "
            "udpsink host=127.0.0.1 port=19984 sync=false async=false", &error));
        if (error || !relay) throw std::runtime_error(error ? error->message : "HEVC relay");
        enc.attach(relay.get());
        if (gst_element_set_state(relay.get(), GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
            throw std::runtime_error("HEVC RTP startup failed");
    }
    auto observer = enc.observe(
        [&](GstBuffer* b, uint64_t)
        {
            std::lock_guard guard(lock);
            samples.add(b);
        });
    GstElement* recording = nullptr;
    auto start = steady_clock::now();
    for (unsigned i = 1; !stopped; ++i)
    {
        std::this_thread::sleep_until(start + seconds(i));
        src->check();
        enc.check(writer && writer->needs_keyframe());
        if (!live && i == 120 && g_getenv("A1_LOCAL_MP4"))
        {
            GError* error = nullptr;
            recording = gst_parse_launch("appsrc name=encoded_camera ! h265parse ! mp4mux ! "
                                         "filesink location=a1-sample.mp4 sync=false", &error);
            if (!recording || error)
                throw std::runtime_error(error ? error->message : "Cannot create recorder");
            enc.attach(recording);
            if (gst_element_set_state(recording, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
                throw std::runtime_error("Cannot start recorder");
            std::cout << "recording started" << std::endl;
        }
        if (recording && (i >= 135 || stopped))
        {
            auto* app = gst_bin_get_by_name(GST_BIN(recording), "encoded_camera");
            gst_app_src_end_of_stream(GST_APP_SRC(app));
            gst_object_unref(app);
            auto* bus = gst_element_get_bus(recording);
            auto* msg = gst_bus_timed_pop_filtered(bus, GST_SECOND,
                static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
            const bool saved = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
            if (msg) gst_message_unref(msg);
            gst_object_unref(bus);
            gst_element_set_state(recording, GST_STATE_NULL);
            gst_object_unref(recording);
            recording = nullptr;
            std::cout << "recording eos=" << saved << std::endl;
        }
        const auto raw = src->snapshot();
        const auto progress = enc.progress();
        Samples s;
        {
            std::lock_guard guard(lock);
            s = samples;
        }
        std::cout << "a1 ms=" << duration_cast<milliseconds>(steady_clock::now() - start).count()
                  << " width=" << raw.width << " height=" << raw.height << " raw=" << raw.frames
                  << " in=" << progress.input.frames << " out=" << progress.output.frames
                  << " au=" << s.frames << " pts=" << s.last << " bad=" << s.bad_pts
                  << " gaps=" << s.gaps << " bytes=" << s.bytes << " keys=" << s.keys
                  << " drops=" << raw.rate_dropped_frames << " rejected=" << raw.rejected_frames << " errors=" << raw.delivery_errors
                  << std::endl;
        if (live && i >= 60)
            return s.frames >= 3590 && !s.bad_pts && !s.gaps && !raw.rejected_frames &&
                   !raw.delivery_errors && !raw.rate_dropped_frames ? 0 : 1;
    }
}
catch (const std::exception& e)
{
    std::cerr << e.what() << std::endl;
    return 1;
}
