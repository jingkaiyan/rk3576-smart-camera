#include "media_input_gate.hpp"
#include "gst_encoded_consumer_limit.hpp"
#include "gst_dma_camera.hpp"
#include "dma_frame_ipc.hpp"
#include "gst_mpp_backend.hpp"
#include "shared_video_source.hpp"
#include "media_stream.hpp"
#include "media_pull_graph.hpp"
#include "gst_timestamp_guard.hpp"
#include "gst_network_error.hpp"
#include <chrono>
#include <gst/gst.h>
#include <linux/videodev2.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <limits>
#include <stdexcept>
#include <vector>

namespace rkrobot
{
int acquire_k7_camera_lease(const std::string& device)
{
    // A device-node lock powers the ISP while merely checking ownership.
    // Keep ownership separate so mode control can choose the route before resume.
    const int lease = ::open(device == "/dev/video52" ? "/run/rk3576-camera-aux.lock" : "/run/rk3576-camera-source.lock",
                             O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lease < 0)
        throw std::runtime_error("camera ownership file unavailable");
    if (::flock(lease, LOCK_EX | LOCK_NB) != 0)
    {
        ::close(lease);
        throw std::runtime_error("camera already leased");
    }
    const int device_fd = ::open(device.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    v4l2_capability capability{};
    const bool matches = device_fd >= 0
        && ::ioctl(device_fd, VIDIOC_QUERYCAP, &capability) == 0
        && std::strcmp(reinterpret_cast<const char*>(capability.card), device == "/dev/video52" ? "rkisp_selfpath" : "rkisp_mainpath") == 0
        && std::strstr(reinterpret_cast<const char*>(capability.bus_info), "rkisp-vir2");
    if (device_fd >= 0)
        ::close(device_fd);
    if (!matches)
    {
        ::close(lease);
        throw std::runtime_error("camera identity mismatch or unavailable");
    }
    return lease;
}

namespace
{
struct DeliveryLimits
{
    guint64 buffers;
    guint64 bytes;
};

DeliveryLimits delivery_limits(bool audio, SharedDeliveryPolicy policy)
{
    if (policy == SharedDeliveryPolicy::Ordered)
    {
        return audio ? DeliveryLimits{64, 128 * 1024} : DeliveryLimits{16, 64 * 1024 * 1024};
    }
    return {audio ? 32u : policy == SharedDeliveryPolicy::SinglePendingVideo ? 1u : 2u, 0};
}

struct Counters
{
    std::atomic<bool> accepting{true};
    std::atomic<std::uint64_t> frames{0}, delivery_latency_ns{0};
    std::atomic<std::uint64_t> rejected{0};
    std::atomic<std::uint64_t> errors{0};
    std::atomic<std::uint64_t> audio{0};
    std::atomic<std::uint64_t> audio_not_ready{0}, audio_invalid{0}, audio_before_base{0};
    std::atomic<std::uint64_t> audio_submitted{0};
    std::atomic<std::uint64_t> audio_first_pts{GST_CLOCK_TIME_NONE};
    std::atomic<std::uint64_t> ordered_overflows{0}, ordered_video_peak{0}, ordered_audio_peak{0};

    static void peak(std::atomic<std::uint64_t>& maximum, std::uint64_t value)
    {
        auto current = maximum.load(std::memory_order_relaxed);
        while (value > current
               && !maximum.compare_exchange_weak(current, value, std::memory_order_relaxed))
        {
        }
    }
};

void use_system_clock(GstElement* pipeline)
{
    auto* clock = gst_system_clock_obtain();
    gst_pipeline_use_clock(GST_PIPELINE(pipeline), clock);
    gst_object_unref(clock);
}

struct Subscriber
{
    GstElement* source;
    GWeakRef pipeline;
    std::shared_ptr<MediaInputGate> gate;
    std::shared_ptr<Counters> counters;
    GstCaps* last_caps{nullptr};
    bool audio;
    bool ordered, failed{false};
    std::uint64_t latency_ns{GST_CLOCK_TIME_NONE};

    Subscriber(GstElement* target,
               GstElement* input,
               std::shared_ptr<Counters> stats,
               bool is_audio,
               bool preserve_order)
        : source(input),
          gate(media_input_gate(target)),
          counters(std::move(stats)),
          audio(is_audio),
          ordered(preserve_order)
    {
        g_weak_ref_init(&pipeline, G_OBJECT(target));
    }

    ~Subscriber()
    {
        if (last_caps)
        {
            gst_caps_unref(last_caps);
        }
        g_weak_ref_clear(&pipeline);
        gst_object_unref(source);
    }

    void set_latency(std::uint64_t value)
    {
        std::lock_guard<std::mutex> admission(gate->mutex);
        if (gate->sealed || value == latency_ns)
        {
            return;
        }
        latency_ns = value;
        // Preserve media PTS. Appsrc must declare capture-to-delivery latency
        // when crossing independent pipelines; a common clock alone is insufficient.
        g_object_set(source, "min-latency", static_cast<gint64>(value), nullptr);
        if (auto* target = GST_ELEMENT(g_weak_ref_get(&pipeline)))
        {
            gst_element_post_message(target, gst_message_new_latency(GST_OBJECT(source)));
            gst_object_unref(target);
        }
    }

    void push(GstBuffer* input, GstClockTime pts, GstClockTime input_base, GstCaps* actual_caps)
    {
        std::lock_guard<std::mutex> admission(gate->mutex);
        if (gate->sealed)
        {
            return;
        }
        if (failed || !counters->accepting)
        {
            return;
        }
        auto* target = GST_ELEMENT(g_weak_ref_get(&pipeline));
        if (!target)
        {
            return;
        }
        const auto base = gst_element_get_base_time(target);
        gst_object_unref(target);
        if (!base || !GST_CLOCK_TIME_IS_VALID(base))
        {
            ++counters->rejected;
            if (audio)
            {
                ++counters->audio_not_ready;
            }
            return;
        }
        if (!GST_CLOCK_TIME_IS_VALID(input_base) || !GST_CLOCK_TIME_IS_VALID(pts)
            || pts >= GST_CLOCK_TIME_NONE - input_base)
        {
            ++counters->rejected;
            if (audio)
            {
                ++counters->audio_invalid;
            }
            return;
        }
        if (pts + input_base < base)
        {
            ++counters->rejected;
            if (audio)
            {
                ++counters->audio_before_base;
            }
            return;
        }
        if (actual_caps && (!last_caps || !gst_caps_is_equal(last_caps, actual_caps)))
        {
            g_object_set(source, "caps", actual_caps, nullptr);
            if (last_caps)
            {
                gst_caps_unref(last_caps);
            }
            last_caps = gst_caps_ref(actual_caps);
        }
        if (ordered)
        {
            // One streaming producer owns this subscription; the consumer can only drain it.
            // Check before enqueueing so nonblocking appsrc cannot grow beyond either limit.
            guint64 count = 0, bytes = 0;
            g_object_get(
                source, "current-level-buffers", &count, "current-level-bytes", &bytes, nullptr);
            Counters::peak(audio ? counters->ordered_audio_peak : counters->ordered_video_peak,
                           count);
            const auto limits = delivery_limits(audio, SharedDeliveryPolicy::Ordered);
            const auto incoming = gst_buffer_get_size(input);
            if (count >= limits.buffers || incoming > limits.bytes
                || bytes > limits.bytes - incoming)
            {
                failed = true;
                ++counters->ordered_overflows;
                auto* error =
                    g_error_new_literal(GST_RESOURCE_ERROR,
                                        GST_RESOURCE_ERROR_NO_SPACE_LEFT,
                                        "Ordered shared media consumer queue limit reached");
                gst_element_post_message(
                    source,
                    gst_message_new_error_with_details(GST_OBJECT(source),
                                                       error,
                                                       nullptr,
                                                       audio ? pcm_consumer_limit_details()
                                                             : raw_consumer_limit_details()));
                g_error_free(error);
                return;
            }
        }
        // Copy metadata, retain the payload memory; never mutate the source PTS.
        auto* buffer = gst_buffer_copy(input);
        if (!buffer)
        {
            ++counters->errors;
            return;
        }
        GST_BUFFER_PTS(buffer) = pts + input_base - base;
        GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_NONE;
        GstFlowReturn flow = GST_FLOW_OK;
        g_signal_emit_by_name(source, "push-buffer", buffer, &flow);
        gst_buffer_unref(buffer);
        if (audio && flow == GST_FLOW_OK)
        {
            ++counters->audio_submitted;
            auto unset = GstClockTime{GST_CLOCK_TIME_NONE};
            counters->audio_first_pts.compare_exchange_strong(unset, pts + input_base - base);
        }
        if (flow != GST_FLOW_OK && flow != GST_FLOW_FLUSHING && flow != GST_FLOW_EOS)
        {
            ++counters->errors;
        }
    }
};
} // namespace

struct SharedVideoSource::Impl
{
    bool camera{false};
    bool nv12{false};
    unsigned camera_bitrate{};
    int configured_width{};
    unsigned encoder_limit{20000000};
    bool network{false};
    int width{};
    int height{};
    std::string raw_caps;
    std::string decoder;
    using Clock = std::chrono::steady_clock;
    Clock::time_point startup{Clock::now()};
    Clock::time_point last_video{startup};
    Clock::time_point last_audio{startup};
    std::uint64_t previous_video{};
    std::uint64_t previous_audio{};
    int lease{-1};
    v4l2_format original{};
    bool saved_format{false};
    GstElement* pipeline{nullptr};
    GstBus* bus{nullptr};
    GstCaps* caps{nullptr};
    GstCaps* audio_caps{nullptr};
    std::shared_ptr<Counters> counters{std::make_shared<Counters>()};
    mutable std::mutex mutex;
    std::vector<std::weak_ptr<Subscriber>> subscribers;
    std::vector<std::weak_ptr<Subscriber>> audio_subscribers;
    std::string failure;
    MediaTimeline timeline;
    bool enforce_pts{false};
    GstTimestampGuard timestamp_guard;
    bool retryable{false};
    bool closed{false};
    bool restored{true};
    std::uint64_t declared_latency_ns{};

    void refresh_delivery_latency()
    {
        const auto observed = counters->delivery_latency_ns.load();
        const auto latency = ((observed + GST_MSECOND - 1) / GST_MSECOND) * GST_MSECOND;
        if (!network || latency == declared_latency_ns)
        {
            return;
        }
        declared_latency_ns = latency;
        std::vector<std::shared_ptr<Subscriber>> targets;
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (const auto* group : {&subscribers, &audio_subscribers})
            {
                for (const auto& weak : *group)
                {
                    if (auto target = weak.lock())
                    {
                        targets.push_back(std::move(target));
                    }
                }
            }
        }
        for (const auto& target : targets)
        {
            target->set_latency(latency);
        }
    }

    ~Impl()
    {
        close();
    }

    bool close()
    {
        if (closed)
        {
            return restored;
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
        if (pipeline)
        {
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
        if (caps)
        {
            gst_caps_unref(caps);
            caps = nullptr;
        }
        if (audio_caps)
        {
            gst_caps_unref(audio_caps);
            audio_caps = nullptr;
        }
        if (saved_format)
        {
            const int fd = ::open("/dev/video51", O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (fd >= 0)
            {
                const auto expected = original.fmt.pix_mp;
                restored = ::ioctl(fd, VIDIOC_S_FMT, &original) == 0;
                v4l2_format actual{};
                actual.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                restored = restored && ::ioctl(fd, VIDIOC_G_FMT, &actual) == 0
                           && actual.fmt.pix_mp.width == expected.width
                           && actual.fmt.pix_mp.height == expected.height
                           && actual.fmt.pix_mp.pixelformat == expected.pixelformat;
                ::close(fd);
            }
            else
            {
                restored = false;
            }
            saved_format = false;
        }
        if (lease >= 0)
        {
            ::close(lease);
            lease = -1;
        }
        closed = true;
        return restored;
    }

    static GstPadProbeReturn allocation(GstPad*, GstPadProbeInfo* info, gpointer)
    {
        auto* query = GST_PAD_PROBE_INFO_QUERY(info);
        if (GST_QUERY_TYPE(query) != GST_QUERY_ALLOCATION)
        {
            return GST_PAD_PROBE_OK;
        }
        // Leave headroom for two bounded subscribers and in-flight GPU/VPU work.
        gst_query_add_allocation_pool(query, nullptr, 0, 12, 0);
        return GST_PAD_PROBE_HANDLED;
    }

    static GstPadProbeReturn caps_event(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        auto& self = *static_cast<Impl*>(data);
        auto* event = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS)
        {
            GstCaps* caps = nullptr;
            gst_event_parse_caps(event, &caps);
            const auto* shape = gst_caps_get_structure(caps, 0);
            int width = 0, height = 0;
            gst_structure_get_int(shape, "width", &width);
            gst_structure_get_int(shape, "height", &height);
            auto* text = gst_caps_to_string(caps);
            {
                std::lock_guard<std::mutex> lock(self.mutex);
                self.width = width;
                self.height = height;
                self.raw_caps = text ? text : "";
            }
            g_free(text);
        }
        return GST_PAD_PROBE_OK;
    }

    static void audio_handoff(GstElement*, GstBuffer* buffer, GstPad* pad, gpointer data) noexcept
    {
        static_cast<Impl*>(data)->deliver(buffer, pad, true);
    }

    static void handoff(GstElement*, GstBuffer* buffer, GstPad* pad, gpointer data) noexcept
    {
        static_cast<Impl*>(data)->deliver(buffer, pad, false);
    }

    void open_graph(const std::string& graph,
                    const char* sink_name,
                    const std::string& format,
                    const StreamOptions* pull = nullptr)
    {
        GError* error = nullptr;
        pipeline = gst_parse_launch(graph.c_str(), &error);
        if (error)
        {
            const std::string detail = error->message;
            g_clear_error(&error);
            throw std::runtime_error(detail);
        }
        if (!pipeline)
        {
            throw std::runtime_error("Shared video pipeline missing");
        }
        caps = format.empty() ? nullptr : gst_caps_from_string(format.c_str());
        if (camera && !g_getenv("RKROBOT_DMA_SOCKET"))
        {
            auto* input = gst_bin_get_by_name(GST_BIN(pipeline), "camera");
            g_object_set(input, "device", "/dev/video51", nullptr);
            gst_object_unref(input);
        }
        if (pull)
        {
            auto* transport = gst_bin_get_by_name(GST_BIN(pipeline), "transport");
            validate_stream_options(*pull);
            g_object_set(transport, "uri", pull->endpoint.c_str(), nullptr);
            gst_object_unref(transport);
            audio_caps = gst_caps_from_string(
                "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1");
            auto* audio = gst_bin_get_by_name(GST_BIN(pipeline), "audio");
            g_signal_connect(audio, "handoff", G_CALLBACK(Impl::audio_handoff), this);
            gst_object_unref(audio);
        }
        if (enforce_pts)
        {
            timestamp_guard.attach(pipeline);
        }
        use_system_clock(pipeline);
        auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), sink_name);
        g_signal_connect(sink, "handoff", G_CALLBACK(Impl::handoff), this);
        auto* pad = gst_element_get_static_pad(sink, "sink");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, caps_event, this, nullptr);
        if (nv12)
        {
            gst_pad_add_probe(
                pad, GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM, allocation, nullptr, nullptr);
        }
        gst_object_unref(pad);
        gst_object_unref(sink);
        bus = gst_element_get_bus(pipeline);
        startup = last_video = last_audio = Clock::now();
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE
            || (!network
                && gst_element_get_state(pipeline, nullptr, nullptr, 3 * GST_SECOND)
                       == GST_STATE_CHANGE_FAILURE))
        {
            throw std::runtime_error("Shared video input could not start");
        }
    }

    void deliver(GstBuffer* buffer, GstPad* pad, bool audio) noexcept
    {
        auto& self = *this;
        if (!self.counters->accepting)
        {
            return;
        }
        GstCaps* caps = nullptr;
        try
        {
            caps = gst_pad_get_current_caps(pad);
            if (audio)
            {
                ++self.counters->audio;
            }
            else
            {
                ++self.counters->frames;
            }
            std::vector<std::shared_ptr<Subscriber>> targets;
            {
                std::lock_guard<std::mutex> lock(self.mutex);
                for (const auto& weak : (audio ? self.audio_subscribers : self.subscribers))
                {
                    if (auto target = weak.lock())
                    {
                        targets.push_back(std::move(target));
                    }
                }
            }
            const auto base = gst_element_get_base_time(self.pipeline);
            auto pts = GST_CLOCK_TIME_NONE;
            auto* event = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0);
            if (event)
            {
                const GstSegment* segment = nullptr;
                gst_event_parse_segment(event, &segment);
                if (segment && segment->format == GST_FORMAT_TIME
                    && GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(buffer)))
                {
                    pts = gst_segment_to_running_time(
                        segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
                }
                gst_event_unref(event);
            }
            if (self.network && !audio && base && GST_CLOCK_TIME_IS_VALID(base)
                && GST_CLOCK_TIME_IS_VALID(pts) && pts < GST_CLOCK_TIME_NONE - base)
            {
                auto* clock = gst_element_get_clock(self.pipeline);
                if (clock)
                {
                    const auto now = gst_clock_get_time(clock);
                    gst_object_unref(clock);
                    if (now >= base + pts)
                    {
                        Counters::peak(self.counters->delivery_latency_ns, now - base - pts);
                    }
                }
            }
            if (self.network)
            {
                const auto observed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          Clock::now().time_since_epoch())
                                          .count();
                std::optional<std::int64_t> running_pts;
                if (GST_CLOCK_TIME_IS_VALID(pts)
                    && pts <= static_cast<GstClockTime>(std::numeric_limits<std::int64_t>::max()))
                {
                    running_pts = static_cast<std::int64_t>(pts);
                }
                std::lock_guard<std::mutex> lock(self.mutex);
                self.timeline.observe(audio,
                                      running_pts,
                                      observed,
                                      GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT));
            }
            for (const auto& target : targets)
            {
                target->push(buffer, pts, base, caps);
            }
        }
        catch (...)
        {
            ++self.counters->errors;
        }
        if (caps)
        {
            gst_caps_unref(caps);
        }
    }
};

CameraProfile camera_profile(const std::string& name)
{
    if (name == "720p")
    {
        return {1280, 720, 30, 4000000};
    }
    if (name == "1080p")
    {
        return {1920, 1080, 30, 8000000};
    }
    if (name == "4k")
    {
        return {3840, 2160, 15, 16000000};
    }
    if (name == "1080p60")
    {
        return {1920, 1080, 60, 12000000};
    }
    if (name == "4k30")
    {
        return {3840, 2160, 30, 20000000};
    }
    if (name == "4k60")
    {
        return {3840, 2160, 60, 20000000};
    }
    throw std::invalid_argument("Unsupported camera profile");
}

SharedVideoSource::SharedVideoSource(bool camera, const std::string& profile_name)
    : impl_(std::make_unique<Impl>())
{
    gst_init(nullptr, nullptr);
    ensure_mpp_color_backend();
    impl_->camera = camera;
    impl_->nv12 = camera;
    const auto profile = camera_profile(profile_name);
    impl_->configured_width = camera ? profile.width : 640;
    if (camera && profile.width == 3840 && profile.fps == 60)
        impl_->encoder_limit = 24000000;
    impl_->camera_bitrate = camera ? profile.recording_bitrate_bps : 0;
    const bool ipc = camera && g_getenv("RKROBOT_DMA_SOCKET");
    if (camera && !ipc)
    {
        impl_->lease = acquire_k7_camera_lease("/dev/video51");
        impl_->original.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        const int format_fd = ::open("/dev/video51", O_RDWR | O_NONBLOCK | O_CLOEXEC);
        const bool saved = format_fd >= 0 && ::ioctl(format_fd, VIDIOC_G_FMT, &impl_->original) == 0;
        if (format_fd >= 0)
            ::close(format_fd);
        if (!saved)
            throw std::runtime_error("camera format snapshot failed");
        impl_->saved_format = true;
    }
    const std::string dimensions = "video/x-raw,format=NV12,width=" + std::to_string(profile.width)
                                   + ",height=" + std::to_string(profile.height);
    const std::string format = camera
                                   ? dimensions + ",framerate=" + std::to_string(profile.fps) + "/1"
                                   : "video/x-raw,format=I420,width=640,height=360,framerate=30/1";
    if (camera && !(ipc ? dmaipc::register_source() : register_dma_camera()))
    {
        throw std::runtime_error("Cannot register the single-FD DMA camera source");
    }
    std::string input = "videotestsrc is-live=true pattern=smpte ! ";
    if (camera)
    {
        const unsigned native_fps = profile.fps > 60 ? profile.fps : 60;
        input = ipc ? "rkdmaipcsrc name=camera" : "rkdmacamerasrc name=camera";
        input += " width=" + std::to_string(profile.width) + " height=" + std::to_string(profile.height)
                 + " framerate=" + std::to_string(native_fps) + " ! ";
        // A nominal 60 Hz sensor can run slightly fast. Preserve its native PTS and every
        // DMA frame unless the consumer explicitly requests a lower frame rate.
        if (profile.fps < native_fps)
        {
            input += dimensions + " ! videorate name=camera_rate drop-only=true max-rate="
                     + std::to_string(profile.fps) + " ! ";
        }
    }
    const std::string graph =
        input + format
        + " ! fakesink name=broadcast signal-handoffs=true sync=false async=false "
          "enable-last-sample=false";
    impl_->open_graph(graph, "broadcast", format);
    check();
}

SharedVideoSource::SharedVideoSource(const StreamOptions& pull, SrtTiming timing)
    : impl_(std::make_unique<Impl>())
{
    gst_init(nullptr, nullptr);
    ensure_mpp_color_backend();
    const auto protocol = validate_stream_options(pull);
    if (pull.direction != StreamDirection::Pull || pull.local_playback)
    {
        throw std::invalid_argument(
            "Shared network source requires pull without independent playback");
    }
    impl_->network = true;
    impl_->enforce_pts = timing == SrtTiming::PreservePts;
    impl_->nv12 = pull.capture.input == RecordingInput::K7Imx415;
    impl_->decoder = impl_->nv12 ? "mppvideodec" : "avdec_h265";
    impl_->open_graph(build_pull_graph(pull, protocol, true, timing), "video", "", &pull);
    check();
}

SharedVideoSource::~SharedVideoSource() = default;

void SharedVideoSource::attach(GstElement* pipeline, SharedDeliveryPolicy policy)
{
    attach_stream(pipeline, false, policy);
}

void SharedVideoSource::attach_audio(GstElement* pipeline, SharedDeliveryPolicy policy)
{
    if (!impl_->network)
    {
        throw std::logic_error("Only a network source owns decoded PCM");
    }
    attach_stream(pipeline, true, policy);
}

bool SharedVideoSource::network() const
{
    return impl_->network;
}

void SharedVideoSource::attach_stream(GstElement* pipeline, bool audio, SharedDeliveryPolicy policy)
{
    const bool single_pending = policy == SharedDeliveryPolicy::SinglePendingVideo;
    if ((policy != SharedDeliveryPolicy::LatestFrame && policy != SharedDeliveryPolicy::Ordered
         && !single_pending)
        || (audio && single_pending))
    {
        throw std::invalid_argument("Invalid shared media delivery policy");
    }
    const bool ordered = policy == SharedDeliveryPolicy::Ordered;
    const auto limits = delivery_limits(audio, policy);
    if (impl_->closed || !impl_->counters->accepting)
    {
        throw std::runtime_error("shared video input closed");
    }
    auto* source = gst_bin_get_by_name(GST_BIN(pipeline), audio ? "microphone" : "camera");
    if (!source || !g_signal_lookup("push-buffer", G_OBJECT_TYPE(source)))
    {
        if (source)
        {
            gst_object_unref(source);
        }
        throw std::runtime_error("shared video requires appsrc named camera");
    }
    const auto* key = audio ? "rk-audio-subscription" : "rk-video-subscription";
    if (g_object_get_data(G_OBJECT(pipeline), key))
    {
        gst_object_unref(source);
        throw std::runtime_error("duplicate video subscription");
    }
    use_system_clock(pipeline);
    g_object_set(source,
                 "caps",
                 audio ? impl_->audio_caps : impl_->caps,
                 "is-live",
                 TRUE,
                 "format",
                 GST_FORMAT_TIME,
                 "block",
                 FALSE,
                 "max-buffers",
                 limits.buffers,
                 "max-bytes",
                 limits.bytes,
                 "max-time",
                 guint64{0},
                 "leaky-type",
                 ordered ? 0 : 2,
                 nullptr);
    auto subscriber =
        std::make_shared<Subscriber>(pipeline, source, impl_->counters, audio, ordered);
    if (impl_->network)
    {
        subscriber->set_latency(impl_->declared_latency_ns);
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto& targets = audio ? impl_->audio_subscribers : impl_->subscribers;
    targets.erase(std::remove_if(targets.begin(),
                                 targets.end(),
                                 [](const auto& value)
                                 {
                                     return value.expired();
                                 }),
                  targets.end());
    if (targets.size() >= (audio ? 3u : 5u))
    {
        throw std::runtime_error("shared video subscriber limit");
    }
    targets.push_back(subscriber);
    g_object_set_data_full(G_OBJECT(pipeline),
                           key,
                           new std::shared_ptr<Subscriber>(std::move(subscriber)),
                           [](gpointer value)
                           {
                               delete static_cast<std::shared_ptr<Subscriber>*>(value);
                           });
}

void SharedVideoSource::check()
{
    if (impl_->closed)
    {
        throw std::runtime_error("shared video input closed");
    }
    auto* message = gst_bus_pop_filtered(
        impl_->bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    if (message)
    {
        impl_->failure = "shared video input stopped";
        impl_->retryable = impl_->network && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
        {
            GError* error = nullptr;
            gst_message_parse_error(message, &error, nullptr);
            if (impl_->network)
            {
                auto* origin_element = GST_MESSAGE_SRC(message);
                auto* factory = origin_element && GST_IS_ELEMENT(origin_element)
                                    ? gst_element_get_factory(GST_ELEMENT(origin_element))
                                    : nullptr;
                const char* name =
                    factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "";
                impl_->retryable =
                    error
                    && retryable_network_input_error(
                        error->domain, error->code, name, impl_->counters->frames.load());
                const auto* origin = GST_MESSAGE_SRC(message);
                impl_->failure = "Network input error: source="
                                 + std::string(origin ? GST_OBJECT_NAME(origin) : "unknown")
                                 + ", code=" + std::to_string(error ? error->code : 0);
            }
            else
            {
                impl_->failure = error ? error->message : impl_->failure;
            }
            g_clear_error(&error);
        }
        gst_message_unref(message);
    }
    if (impl_->network && impl_->failure.empty())
    {
        impl_->refresh_delivery_latency();
        const auto now = Impl::Clock::now();
        const auto video = impl_->counters->frames.load();
        const auto audio = impl_->counters->audio.load();
        if (video != impl_->previous_video)
        {
            impl_->previous_video = video;
            impl_->last_video = now;
        }
        if (audio != impl_->previous_audio)
        {
            impl_->previous_audio = audio;
            impl_->last_audio = now;
        }
        if ((!video || !audio) && now - impl_->startup > std::chrono::seconds(5))
        {
            impl_->failure = "Network H.265/AAC startup deadline exceeded";
            impl_->retryable = true;
        }
        else if (video && audio
                 && (now - impl_->last_video > std::chrono::seconds(2)
                     || now - impl_->last_audio > std::chrono::seconds(2)))
        {
            impl_->failure = "Network audio/video progress stalled";
            impl_->retryable = true;
        }
    }
    if (impl_->enforce_pts)
    {
        const auto status = impl_->timestamp_guard.snapshot();
        if (status.fault != TimestampFault::None)
        {
            impl_->failure =
                std::string("Network input timestamp fault: ") + timestamp_fault_name(status.fault);
            impl_->retryable = true;
        }
    }
    if (!impl_->failure.empty())
    {
        if (impl_->network)
        {
            quiesce_network();
        }
        throw std::runtime_error(impl_->failure);
    }
}

void SharedVideoSource::quiesce_network()
{
    if (!impl_->network)
    {
        throw std::logic_error("Only network input can be quiesced for recovery");
    }
    if (impl_->counters->accepting.exchange(false) && impl_->pipeline)
    {
        gst_element_set_state(impl_->pipeline, GST_STATE_NULL);
    }
}

bool SharedVideoSource::retryable_network_failure() const
{
    return impl_->network && !impl_->failure.empty() && impl_->retryable;
}

SharedVideoSnapshot SharedVideoSource::snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    unsigned count = 0;
    for (const auto& value : impl_->subscribers)
    {
        count += !value.expired();
    }
    SharedVideoSnapshot result;
    result.frames = impl_->counters->frames;
    result.delivery_latency_ns = impl_->declared_latency_ns;
    if (impl_->camera && impl_->pipeline)
    {
        auto* camera = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "camera");
        if (camera)
        {
            g_object_get(camera,
                         "pool-size",
                         &result.capture_pool_size,
                         "leased-peak",
                         &result.capture_leased_peak,
                         "sequence-gaps",
                         &result.capture_sequence_gaps,
                         "capture-frames",
                         &result.capture_frames,
                         "dequeue-wait-us",
                         &result.capture_wait_us,
                         "dequeue-wait-max-us",
                         &result.capture_wait_max_us,
                         nullptr);
            gst_object_unref(camera);
        }
        auto* rate = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "camera_rate");
        if (rate)
        {
            g_object_get(rate,
                         "in",
                         &result.native_frames,
                         "out",
                         &result.rate_output_frames,
                         "drop",
                         &result.rate_dropped_frames,
                         nullptr);
            gst_object_unref(rate);
        }
        else
        {
            result.native_frames = result.rate_output_frames = result.frames;
        }
    }
    result.rejected_frames = impl_->counters->rejected;
    result.delivery_errors = impl_->counters->errors;
    result.subscribers = count;
    result.audio_frames = impl_->counters->audio;
    result.ordered_queue_overflows = impl_->counters->ordered_overflows;
    result.ordered_video_peak = impl_->counters->ordered_video_peak;
    result.ordered_audio_peak = impl_->counters->ordered_audio_peak;
    result.audio_target_not_ready = impl_->counters->audio_not_ready;
    result.audio_invalid_time = impl_->counters->audio_invalid;
    result.audio_before_target_base = impl_->counters->audio_before_base;
    result.audio_submitted = impl_->counters->audio_submitted;
    result.audio_first_submitted_pts_ns = impl_->counters->audio_first_pts;
    for (const auto& value : impl_->audio_subscribers)
    {
        result.audio_subscribers += !value.expired();
    }
    result.width = impl_->width;
    result.height = impl_->height;
    result.raw_caps = impl_->raw_caps;
    result.decoder = impl_->decoder;
    result.timeline = impl_->timeline.snapshot();
    result.timestamp_guard_enabled = impl_->enforce_pts;
    if (impl_->enforce_pts)
    {
        const auto status = impl_->timestamp_guard.snapshot();
        result.timestamp_fault = timestamp_fault_name(status.fault);
        result.timestamp_rejected = status.rejected;
    }
    return result;
}

unsigned SharedVideoSource::encoder_bitrate_limit() const
{
    return impl_->encoder_limit;
}

int SharedVideoSource::configured_width() const
{
    return impl_->configured_width;
}

bool SharedVideoSource::camera() const
{
    return impl_->camera;
}

bool SharedVideoSource::nv12() const
{
    return impl_->nv12;
}

unsigned SharedVideoSource::recording_bitrate() const
{
    return impl_->camera_bitrate;
}

bool SharedVideoSource::close()
{
    return impl_->close();
}
} // namespace rkrobot
