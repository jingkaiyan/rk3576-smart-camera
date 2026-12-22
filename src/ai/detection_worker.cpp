#include "isp_selfpath.hpp"
#include "rkcam_gst_trace.hpp"
#include "aux_phase.hpp"
#include "gst_dma_camera.hpp"
#include "dma_color.hpp"
#include "ai_frame_budget.hpp"
#include "thread_policy.hpp"
#include "gst_thread_policy.hpp"
#include "detection_worker.hpp"
#include "shared_video_source.hpp"
#include "rga_preprocessor.hpp"
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <atomic>
#include <cstdlib>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <malloc.h>

namespace rkrobot
{
namespace
{
using Clock = std::chrono::steady_clock;

double milliseconds(Clock::duration duration)
{
    return std::chrono::duration<double, std::milli>(duration).count();
}

void copy_detection_image(DetectionImage& image, const unsigned char* rgb, int side, float aspect)
{
    const float content_width = aspect >= 1 ? side : side * aspect;
    const float content_height = aspect >= 1 ? side / aspect : side;
    const int left = int((side - content_width) / 2);
    const int top = int((side - content_height) / 2);
    // Average each source footprint instead of picking one pixel. Point
    // sampling makes fine background edges flicker under subpixel camera shake.
    for (int y = 0; y < DetectionImage::side; ++y)
    {
        const int y0 = top + int(y * content_height / DetectionImage::side);
        const int y1 = top + int((y + 1) * content_height / DetectionImage::side);
        for (int x = 0; x < DetectionImage::side; ++x)
        {
            const int x0 = left + int(x * content_width / DetectionImage::side);
            const int x1 = left + int((x + 1) * content_width / DetectionImage::side);
            unsigned total = 0, samples = 0;
            for (int row = y0; row < std::max(y0 + 1, y1); ++row)
                for (int col = x0; col < std::max(x0 + 1, x1); ++col)
                {
                    const auto* pixel = rgb + 3 * (row * side + col);
                    total += 77 * pixel[0] + 150 * pixel[1] + 29 * pixel[2];
                    ++samples;
                }
            image.luma[y * DetectionImage::side + x] = total / (samples * 256);
        }
    }
}

struct Sample
{
    GstSample* value{};

    ~Sample()
    {
        reset();
    }

    void reset()
    {
        if (auto* sample = std::exchange(value, nullptr))
        {
            gst_sample_unref(sample);
        }
    }
};

struct VideoFrame
{
    GstVideoFrame value{};
    bool mapped{};

    ~VideoFrame()
    {
        unmap();
    }

    void unmap()
    {
        if (std::exchange(mapped, false))
        {
            gst_video_frame_unmap(&value);
        }
    }
};
} // namespace

// Low-rate inference needs room for one sample interval plus end-to-end processing.
static std::uint64_t overlay_lifetime_ns(unsigned fps)
{
    // At 15 fps two samples plus ISP and inference time can exceed 120 ms.
    if (fps > 12)
        return std::clamp<std::uint64_t>(2'000'000'000ULL / fps + 100'000'000ULL,
                                         120'000'000ULL, 250'000'000ULL);
    return std::min(500'000'000ULL,
                                             1'000'000'000ULL / std::max(1U, fps) + 180'000'000ULL);
}

struct DetectionWorker::Impl
{
    GstElement* pipeline{};
    GstElement* sink{};
    GstBus* bus{};
    std::atomic<bool> stopping{false};
    std::thread worker;
    mutable std::mutex mutex;
    std::condition_variable published;
    DetectionSnapshot stats;
    DetectionTracker tracker;
    struct Overlay
    {
        std::uint64_t input_ns{};
        std::vector<Detection> boxes;
    };
    std::deque<Overlay> overlays;
    Clock::time_point completed{};
    bool rga{}, direct{};

    std::atomic<unsigned> max_fps{30};

    ~Impl()
    {
        stop();
    }

    void stop()
    {
        const bool released_pipeline = pipeline != nullptr;
        stopping = true;
        if (worker.joinable())
        {
            worker.join();
        }
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
        }
        if (bus)
        {
            gst_object_unref(bus);
            bus = nullptr;
        }
        if (sink)
        {
            gst_object_unref(sink);
            sink = nullptr;
        }
        if (pipeline)
        {
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            stats.active = false;
            stats.boxes.clear();
            tracker.clear();
            overlays.clear();
        }
        // RKNN and preprocessing allocate large temporary heaps. Reclaim unused
        // pages only after join/NULL/unref, never on the per-frame path.
        if (released_pipeline)
        {
            const auto began = Clock::now();
            malloc_trim(0);
            g_printerr("event=detection_heap_release trim_us=%lld\n",
                       static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                           Clock::now() - began).count()));
        }
    }

    void check_bus()
    {
        auto* message = gst_bus_pop_filtered(
            bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        if (!message)
        {
            return;
        }
        std::string detail = "Detection input ended";
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
        {
            GError* error = nullptr;
            gst_message_parse_error(message, &error, nullptr);
            if (error)
            {
                detail = error->message;
            }
            g_clear_error(&error);
        }
        gst_message_unref(message);
        throw std::runtime_error(detail);
    }

    void run(const std::string& path,
             DetectionCores cores,
             const std::shared_ptr<SharedVideoSource>& source) noexcept
    {
        try
        {
            const bool parallel = cores == DetectionCores::Split;
            ObjectDetector detector(path, parallel ? DetectionCores::Core0 : cores);
            std::unique_ptr<ObjectDetector> second;
            if (parallel)
            {
                second = std::make_unique<ObjectDetector>(path, DetectionCores::Core1);
            }
            const int side = detector.input_size();
            std::unique_ptr<RgaPreprocessor> preprocessor;
            // Each in-flight RKNN job owns its output until its future is consumed.
            std::unique_ptr<RgaPreprocessor> other;
            if (rga && !direct)
            {
                preprocessor = std::make_unique<RgaPreprocessor>(side);
            }
            if (parallel && rga && !direct)
            {
                other = std::make_unique<RgaPreprocessor>(side);
            }
            if (!rga)
            {
                auto* filter = gst_bin_get_by_name(GST_BIN(pipeline), "preprocess-format");
                auto* caps = gst_caps_new_simple("video/x-raw",
                                                 "format",
                                                 G_TYPE_STRING,
                                                 "RGB",
                                                 "width",
                                                 G_TYPE_INT,
                                                 side,
                                                 "height",
                                                 G_TYPE_INT,
                                                 side,
                                                 "pixel-aspect-ratio",
                                                 GST_TYPE_FRACTION,
                                                 1,
                                                 1,
                                                 nullptr);
                g_object_set(filter, "caps", caps, nullptr);
                gst_caps_unref(caps);
                gst_object_unref(filter);
            }
            // Fix model-sized caps before any source buffer can negotiate them.
            // Starting first races 640 -> 512 renegotiation with live input.
            if (stopping)
            {
                return;
            }
            if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
            {
                throw std::runtime_error("Cannot start detection branch");
            }
            const auto run_started = Clock::now();
            {
                std::lock_guard<std::mutex> lock(mutex);
                stats.ready = true;
                stats.input_size = side;
            }
            const std::size_t tensor_bytes = side * side * 3;
            std::array<std::vector<unsigned char>, 2> tensors;
            std::array<std::unique_ptr<DmaColor>, 2> dma;
            if (direct)
            {
                for (unsigned i = 0; i < 2; ++i)
                {
                    auto& model = i ? *second : detector;
                    model.bind_rgb_input();
                    if (model.bound_fd() < 0)
                    {
                        throw std::runtime_error("RKNN input is not exportable");
                    }
                    // Initialize the letterbox only once per independently owned slot.
                    std::memset(model.bound_rgb_input(), 0, tensor_bytes);
                    model.sync_bound(true);
                    dma[i] = std::make_unique<DmaColor>(model.bound_fd());
                }
            }
            else if (!rga)
            {
                const char* bind = std::getenv("RKROBOT_RKNN_BOUND_INPUT");
                if (bind && std::string(bind) == "1")
                {
                    detector.bind_rgb_input();
                    if (parallel) second->bind_rgb_input();
                }
                else
                {
                    tensors[0].resize(tensor_bytes);
                    if (parallel) tensors[1].resize(tensor_bytes);
                }
            }
            struct Result
            {
                std::vector<Detection> boxes;
                GstClockTime pts;
                double preprocess_ms, inference_ms;
                bool range_normalized;
            };
            // Matching searches by timestamp, so history need not be stored chronologically.
            // Reuse eight image slots instead of allocating a deque block each frame.
            std::vector<DetectionImage> images;
            images.reserve(8);
            std::size_t latest_image = 0;
            SceneMotionWorker motion_detector;
            const auto update_overlay = [&]
            {
                if (images.empty() || !stats.input_ns)
                {
                    return;
                }
                const auto& latest = images[latest_image];
                unsigned attempts = 0, matches = 0, shifts = 0;
                auto boxes = tracker.boxes_at(latest.input_ns,
                    [&](Detection& box, std::uint64_t reference_ns)
                    {
                        if (reference_ns == latest.input_ns || attempts == 4)
                        {
                            return false;
                        }
                        const auto reference = std::find_if(images.begin(), images.end(),
                            [reference_ns](const DetectionImage& image)
                            { return image.input_ns == reference_ns; });
                        if (reference == images.end())
                        {
                            return false;
                        }
                        ++attempts;
                        const float x = box.x, y = box.y;
                        if (!locate_detection(*reference, latest, box))
                        {
                            return false;
                        }
                        ++matches;
                        if (box.x != x || box.y != y)
                        {
                            ++shifts;
                        }
                        return true;
                    });
                std::lock_guard<std::mutex> lock(mutex);
                if (!overlays.empty() && overlays.back().input_ns == latest.input_ns)
                {
                    overlays.pop_back();
                }
                if (matches)
                {
                    stats.visual_matches += matches;
                    stats.visual_motion_matches += shifts;
                    overlays.push_back({latest.input_ns, std::move(boxes)});
                    if (overlays.size() > 4)
                    {
                        overlays.pop_front();
                    }
                }
            };
            const auto publish = [&](Result result)
            {
                auto& [boxes, pts, preprocess_ms, inference_ms, range_normalized] = result;
                retain_person_detections(boxes);
                auto* clock = gst_element_get_clock(pipeline);
                const auto now = clock ? gst_clock_get_time(clock) : GST_CLOCK_TIME_NONE;
                if (clock)
                {
                    gst_object_unref(clock);
                }
                const auto base = gst_element_get_base_time(pipeline);
                const bool valid = GST_CLOCK_TIME_IS_VALID(pts) && GST_CLOCK_TIME_IS_VALID(now)
                                   && now >= base && now - base >= pts;
                const double age = valid ? double(now - base - pts) / GST_MSECOND : 1000;
                SceneMotion motion;
                if (valid && age <= 250)
                {
                    const auto image = std::find_if(images.begin(), images.end(),
                        [base, pts](const DetectionImage& image) { return image.input_ns == base + pts; });
                    if (image != images.end())
                        motion = motion_detector.submit(*image);
                }
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    ++stats.frames;
                    stats.preprocess_ms = preprocess_ms;
                    stats.preprocess_total_ms += stats.preprocess_ms;
                    stats.inference_total_ms += inference_ms;
                    stats.elapsed_ms = milliseconds(Clock::now() - run_started);
                    stats.rga_calls += direct ? 2 : unsigned(rga);
                    stats.range_normalized = range_normalized;
                    stats.inference_ms = inference_ms;
                    stats.frame_age_ms = age;
                    stats.input_ns = valid ? base + pts : 0;
                    stats.motion = std::move(motion);
                    if (age > 500)
                    {
                        ++stats.stale_results;
                        stats.boxes.clear();
                        tracker.clear();
                        overlays.clear();
                    }
                    else
                    {
                        tracker.update(boxes, stats.input_ns, overlay_lifetime_ns(max_fps.load()));
                        stats.peak_boxes = std::max<std::uint64_t>(stats.peak_boxes, boxes.size());
                        stats.boxes = std::move(boxes);
                    }
                    completed = Clock::now();
                }
                if (age <= 500)
                {
                    update_overlay();
                }
                published.notify_all();
            };
            // Keep at most two jobs. The oldest result is delivered first, so
            // the tracker and ROI consume the original input order.
            // Keep one worker on each RKNN model rather than creating an
            // operating-system thread for every frame.
            struct InferenceWorker
            {
                std::mutex mutex;
                std::condition_variable ready;
                std::packaged_task<Result()> job;
                bool stopping{};
                std::thread thread;

                InferenceWorker() : thread([this]
                {
                    threads::apply(threads::Role::Npu);
                    for (;;)
                    {
                        std::packaged_task<Result()> next;
                        {
                            std::unique_lock<std::mutex> lock(mutex);
                            ready.wait(lock, [this] { return stopping || job.valid(); });
                            if (!job.valid())
                                return;
                            next = std::move(job);
                        }
                        next();
                    }
                }) {}

                ~InferenceWorker()
                {
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        stopping = true;
                    }
                    ready.notify_one();
                    thread.join();
                }

                std::future<Result> submit(std::packaged_task<Result()> next)
                {
                    auto result = next.get_future();
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        job = std::move(next);
                    }
                    ready.notify_one();
                    return result;
                }
            };
            std::array<std::unique_ptr<InferenceWorker>, 2> workers;
            if (parallel)
            {
                for (auto& executor : workers)
                    executor = std::make_unique<InferenceWorker>();
            }
            std::deque<std::future<Result>> pending;
            unsigned next_core = 0;
            auto last_frame = Clock::now();
            while (!stopping)
            {
                check_bus();
                while (!pending.empty()
                       && (pending.size() == 2 || pending.front().wait_for(std::chrono::seconds(0))
                                                    == std::future_status::ready))
                {
                    publish(pending.front().get());
                    pending.pop_front();
                }
                if (max_fps.load() == 0)
                {
                    // A closed input valve is intentional; do not report a camera stall.
                    last_frame = Clock::now();
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }
                // While a core is busy, check for its result before waiting a full input frame.
                const auto wait = pending.empty() ? 100 * GST_MSECOND : 2 * GST_MSECOND;
                Sample sample{gst_app_sink_try_pull_sample(GST_APP_SINK(sink), wait)};
                if (!sample.value)
                {
                    if (Clock::now() - last_frame > std::chrono::seconds(5))
                    {
                        throw std::runtime_error("Detection input stalled");
                    }
                    continue;
                }
                last_frame = Clock::now();
                if (max_fps.load() == 0)
                {
                    continue;
                }
                const auto preprocess_started = Clock::now();
                GstVideoInfo info{};
                if (!gst_video_info_from_caps(&info, gst_sample_get_caps(sample.value)))
                {
                    throw std::runtime_error("Missing detection frame caps");
                }
                auto* buffer = gst_sample_get_buffer(sample.value);
                // videorate is the sole pacer. Discard aged camera samples before
                // mapping them or consuming either RKNN input slot.
                if (source->camera() && GST_BUFFER_PTS_IS_VALID(buffer))
                {
                    const auto origin = gst_element_get_base_time(pipeline);
                    if (GST_CLOCK_TIME_IS_VALID(origin) &&
                        GST_BUFFER_PTS(buffer) < GST_CLOCK_TIME_NONE - origin &&
                        expired_ai_input(gst_util_get_timestamp(), origin + GST_BUFFER_PTS(buffer)))
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        ++stats.expired_inputs;
                        continue;
                    }
                }
                const auto trace_id=rkcam::identity(buffer);
                VideoFrame frame;
                const unsigned char* tensor = nullptr;
                bool range_normalized = false;
                if (direct)
                {
                    auto& model = next_core ? *second : detector;
                    rkcam::mark(rkcam::RgaStart,trace_id);
                    if (!dma[next_core]->process(buffer, info))
                    {
                        throw std::runtime_error("Unsupported DMA input or RGA CSC failure");
                    }
                    // Motion estimation reads the small RGB tensor, never the raw 4K frame.
                    rkcam::mark(rkcam::RgaDone,trace_id);
                    model.sync_bound(false);
                    tensor = model.bound_rgb_input();
                    range_normalized = true;
                }
                else
                {
                    frame.mapped = gst_video_frame_map(&frame.value, &info, buffer, GST_MAP_READ);
                    if (!frame.mapped)
                    {
                        throw std::runtime_error("Cannot map detection frame");
                    }
                    if (rga)
                    {
                        if (GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_NV12)
                        {
                            throw std::runtime_error("RGA branch requires NV12 capture");
                        }
                        const auto matrix = info.colorimetry.matrix;
                        if (matrix != GST_VIDEO_COLOR_MATRIX_BT709
                            && matrix != GST_VIDEO_COLOR_MATRIX_BT601)
                        {
                            throw std::runtime_error("Unsupported YUV color matrix for RGA");
                        }
                        Nv12FrameView view{static_cast<const unsigned char*>(
                                               GST_VIDEO_FRAME_PLANE_DATA(&frame.value, 0)),
                                           static_cast<const unsigned char*>(
                                               GST_VIDEO_FRAME_PLANE_DATA(&frame.value, 1)),
                                           GST_VIDEO_INFO_WIDTH(&info),
                                           GST_VIDEO_INFO_HEIGHT(&info),
                                           GST_VIDEO_FRAME_PLANE_STRIDE(&frame.value, 0),
                                           GST_VIDEO_FRAME_PLANE_STRIDE(&frame.value, 1),
                                           matrix == GST_VIDEO_COLOR_MATRIX_BT709,
                                           info.colorimetry.range == GST_VIDEO_COLOR_RANGE_0_255};
                        tensor = (next_core ? *other : *preprocessor).convert(view);
                        range_normalized = view.bt709 && view.full_range;
                    }
                    else
                    {
                        if (GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_RGB)
                        {
                            throw std::runtime_error("Expected RGB software preprocessing output");
                        }
                        if (GST_VIDEO_INFO_WIDTH(&info) != side
                            || GST_VIDEO_INFO_HEIGHT(&info) != side)
                        {
                            if (Clock::now() - run_started > std::chrono::seconds(5))
                            {
                                throw std::runtime_error(
                                    "Software preprocessing size negotiation failed");
                            }
                            continue; // Discard a queued sample from before caps renegotiation.
                        }
                        const auto* data = static_cast<const unsigned char*>(
                            GST_VIDEO_FRAME_PLANE_DATA(&frame.value, 0));
                        const auto stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame.value, 0);
                        if (stride < side * 3)
                        {
                            throw std::runtime_error("Invalid RGB stride");
                        }
                        auto* dst = tensors[next_core].empty()
                                        ? (next_core ? *second : detector).bound_rgb_input()
                                        : tensors[next_core].data();
                        for (int row = 0; row < side; ++row)
                        {
                            std::memcpy(dst + row * side * 3, data + row * stride, side * 3);
                        }
                        tensor = dst;
                    }
                }
                const auto pts = GST_BUFFER_PTS(buffer);
                // Both preprocessors own the model input after conversion.
                frame.unmap();
                sample.reset();
                const auto input = source->snapshot();
                if (input.width <= 0 || input.height <= 0)
                {
                    throw std::runtime_error("Detection source dimensions unavailable");
                }
                const auto aspect = static_cast<float>(input.width) / input.height;
                const auto base = gst_element_get_base_time(pipeline);
                if (GST_CLOCK_TIME_IS_VALID(pts) && GST_CLOCK_TIME_IS_VALID(base))
                {
                    const auto time = base + pts;
                    if (!images.empty() && time <= images[latest_image].input_ns)
                    {
                        images.clear();
                        std::lock_guard<std::mutex> lock(mutex);
                        overlays.clear();
                    }
                    if (images.size() < 8)
                    {
                        latest_image = images.size();
                        images.emplace_back();
                    }
                    else
                    {
                        latest_image = (latest_image + 1) % images.size();
                    }
                    auto& image = images[latest_image];
                    image.input_ns = time;
                    copy_detection_image(image, tensor, side, aspect);
                    update_overlay();
                }
                const auto prep_ms = milliseconds(Clock::now() - preprocess_started);
                auto infer = [aspect, pts, prep_ms, range_normalized,trace_id](ObjectDetector& model,
                                                                    const unsigned char* data,
                                                                    std::size_t size)
                {
                    const auto began = Clock::now();
                    rkcam::mark(rkcam::InferStart,trace_id);
                    auto boxes = model.infer(data, size, aspect);
                    rkcam::mark(rkcam::InferDone,trace_id);
                    return Result{std::move(boxes), pts, prep_ms,
                                  milliseconds(Clock::now() - began), range_normalized};
                };
                if (parallel)
                {
                    auto& model = next_core ? *second : detector;
                    auto* context = &model;
                    pending.push_back(workers[next_core]->submit(std::packaged_task<Result()>(
                        [infer, context, data = tensor, size = tensor_bytes]
                        { return infer(*context, data, size); })));
                    next_core ^= 1;
                }
                else
                {
                    publish(infer(detector, tensor, tensor_bytes));
                }
            }
        }
        catch (const std::exception& error)
        {
            std::lock_guard<std::mutex> lock(mutex);
            stats.error = error.what();
            stats.active = false;
            stats.boxes.clear();
        }
    }
};

DetectionWorker::DetectionWorker()
    : impl_(std::make_unique<Impl>())
{
}

DetectionWorker::~DetectionWorker() = default;

void DetectionWorker::start(const std::shared_ptr<SharedVideoSource>& source,
                            const std::string& model,
                            DetectionCores cores,
                            bool use_rga,
                            std::optional<unsigned> initial_rate,
                            bool dma_selfpath)
{
    stop();
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stats = {};
        if (dma_selfpath
            && (!source->camera() || !source->nv12() || !use_rga || cores != DetectionCores::Split
                || (source->configured_width() != 3840 && source->configured_width() != 1920)))
        {
            throw std::invalid_argument("Invalid DMA selfpath profile");
        }
        impl_->direct = dma_selfpath;
        impl_->stats.selfpath = source->camera() && (source->configured_width() == 3840 || dma_selfpath)
                                && (dma_selfpath || std::getenv("RKROBOT_AI_SELFPATH") != nullptr);
        impl_->rga = source->nv12() && use_rga;
        impl_->stats.rga = impl_->rga;
        impl_->completed = {};
    }
    impl_->stopping = false;
    try
    {
        GError* error = nullptr;
        const unsigned rate = initial_rate.value_or(cores == DetectionCores::Split ? 60 : 30);
        impl_->max_fps = rate;
        const auto cap = std::to_string(std::max(1U, rate));
        const auto caps_ceiling = std::to_string(cores == DetectionCores::Split ? 60 : 30);
        const bool auxiliary = impl_->stats.selfpath;
        std::string graph = "appsrc name=camera ! ";
        if (auxiliary)
        {
            // The session manager reserves this node exclusively before starting AI.
            const std::string node =
                dma_selfpath ? "/dev/video52" : std::getenv("RKROBOT_AI_SELFPATH");
            const bool shared = dma_selfpath && g_getenv("K7_AUX_SOCKET");
            if (!shared)
                prepare_selfpath(node, source->configured_width());
            if (shared)
            {
                if (!dmaipc::register_source())
                    throw std::runtime_error("Missing auxiliary DMA client");
                graph = g_strcmp0(g_getenv("K7_AUX_SIZE"), "720p") == 0
                    ? "rkdmaipcsrc name=shared_aux auxiliary=true width=1280 height=720 framerate=60 ! "
                    : "rkdmaipcsrc name=shared_aux auxiliary=true width=1920 height=1080 framerate=60 ! ";
            }
            else if (dma_selfpath)
            {
                if (!register_dma_camera())
                {
                    throw std::runtime_error("Missing camera source");
                }
                graph = "rkdmacamerasrc name=aux device=" + node
                        + " width=640 height=360 framerate=60 ! ";
            }
            else
            {
                graph = "v4l2src name=aux io-mode=dmabuf device=" + node
                        + " ! video/x-raw,format=NV12,width=640,height=360,colorimetry=1:3:5:1 ! ";
            }
        }
        graph += std::string("valve name=detection-input drop-mode=forward-sticky-events drop=")
                 + (rate == 0 ? "true" : "false")
                 + " ! videorate name=detection-rate drop-only=true max-rate=" + cap
                 + " ! video/x-raw,framerate=(fraction)[1/1," + caps_ceiling + "/1] ";
        if (!impl_->rga)
        {
            graph += "! videoscale add-borders=true ! videoconvert "
                     "! capsfilter name=preprocess-format "
                     "caps=video/x-raw,format=RGB,width=640,height=640,pixel-aspect-ratio=1/1 ";
        }
        graph +=
            "! appsink name=detection sync=false max-buffers=1 drop=true enable-last-sample=false";
        impl_->pipeline = gst_parse_launch(graph.c_str(), &error);
        if (error)
        {
            const std::string detail = error->message;
            g_clear_error(&error);
            throw std::runtime_error(detail);
        }
        if (!impl_->pipeline)
        {
            throw std::runtime_error("Cannot create detection branch");
        }
        if (dma_selfpath && g_getenv("K7_AUX_SOCKET")
            && !(source->configured_width()==1920 && g_strcmp0(g_getenv("K7_AUX_FULL_AI"), "1")==0)
            && !split_aux_phase(impl_->pipeline, false))
            throw std::runtime_error("Missing AI auxiliary phase");
        // The shared ISP input only forwards descriptors here. Keep device DQBUF on Capture.
        if (dma_selfpath && g_getenv("K7_AUX_SOCKET"))
            threads::bind_tasks(impl_->pipeline,threads::Role::Npu);
        impl_->sink = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "detection");
        impl_->bus = gst_element_get_bus(impl_->pipeline);
        // appsrc already separates capture from preprocessing and keeps one pending frame.
        if (!auxiliary)
            source->attach(impl_->pipeline, SharedDeliveryPolicy::SinglePendingVideo);
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->stats.active = true;
        }
        impl_->worker = std::thread(
            [this, model, cores, source]
            {
                threads::apply(threads::Role::Perception);
                impl_->run(model, cores, source);
            });
    }
    catch (...)
    {
        stop();
        throw;
    }
}

void DetectionWorker::stop()
{
    impl_->stop();
}

std::vector<Detection> DetectionWorker::display_boxes(std::uint64_t displayed_input_ns) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto fps = impl_->max_fps.load();
    const auto lifetime = overlay_lifetime_ns(fps);
    if (!detection_result_usable(impl_->stats, fps, milliseconds(Clock::now() - impl_->completed))
        || Clock::now() - impl_->completed > std::chrono::nanoseconds(lifetime))
    {
        return {};
    }
    const Impl::Overlay* nearest = nullptr;
    std::uint64_t error = 8'000'000; // Less than half one 60 Hz frame.
    for (const auto& overlay : impl_->overlays)
    {
        const auto distance = displayed_input_ns >= overlay.input_ns
                                  ? displayed_input_ns - overlay.input_ns
                                  : overlay.input_ns - displayed_input_ns;
        if (distance < error)
        {
            nearest = &overlay;
            error = distance;
        }
    }
    return nearest ? nearest->boxes : impl_->tracker.boxes_at(displayed_input_ns, {}, lifetime);
}

void DetectionWorker::wait_for_result(std::uint64_t previous) const
{
    std::unique_lock<std::mutex> lock(impl_->mutex);
    impl_->published.wait_for(lock, std::chrono::milliseconds(80), [&] {
        return impl_->stats.frames != previous || !impl_->stats.error.empty();
    });
}

DetectionSnapshot DetectionWorker::snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto result = impl_->stats;
    if (impl_->completed != Clock::time_point{})
    {
        result.result_age_ms = milliseconds(Clock::now() - impl_->completed);
    }
    result.usable = detection_result_usable(result, impl_->max_fps.load(), result.result_age_ms);
    if (!result.usable)
    {
        result.boxes.clear();
        result.motion = {};
    }
    return result;
}
} // namespace rkrobot

namespace rkrobot
{
void DetectionWorker::set_rate_limit(unsigned fps)
{
    if (fps > 60)
    {
        throw std::invalid_argument("detection rate must be 0..60");
    }
    impl_->max_fps = fps;
    if (!fps)
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->tracker.clear();
        impl_->overlays.clear();
        impl_->stats.boxes.clear();
    }
    if (impl_->pipeline)
    {
        auto* valve = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "detection-input");
        auto* rate = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "detection-rate");
        if (rate)
        {
            g_object_set(rate, "max-rate", static_cast<int>(std::max(1U, fps)), nullptr);
            gst_object_unref(rate);
        }
        if (valve)
        {
            g_object_set(valve, "drop", fps == 0, nullptr);
            gst_object_unref(valve);
        }
    }
}

unsigned DetectionWorker::rate_limit() const
{
    return impl_->max_fps.load();
}
} // namespace rkrobot
