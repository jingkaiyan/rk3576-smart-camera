#include <sys/un.h>
#include <sys/socket.h>
#include "gst_thread_policy.hpp"
#include "thread_policy.hpp"
#include "media_input_gate.hpp"
#include "shared_video_source.hpp"
#include "gst_mpp_backend.hpp"
#include "media_stream.hpp"
#include "shared_video_encoder.hpp"
#include "gst_keyframe.hpp"
#include "media_pull_graph.hpp"
#include "media_capture.hpp"
#include "gst_speech_filter.hpp"
#include "gst_speech_branch.hpp"
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <deque>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

namespace rkrobot
{
namespace
{
// Limits are shared by graph construction and runtime supervision.
constexpr unsigned network_max_buffers = 64;
constexpr unsigned network_max_bytes = 1024 * 1024;
constexpr std::uint64_t network_max_time_ns = 500000000;
constexpr auto startup_timeout = std::chrono::seconds(5);
constexpr auto progress_timeout = std::chrono::seconds(2);
constexpr auto drain_timeout = std::chrono::seconds(2);
// Local EOS only means that srtsink accepted the final buffers. Keep the live
// connection open for a bounded receiver-delivery grace period, not an ACK.
constexpr auto srt_tail_grace = std::chrono::seconds(2);
constexpr auto poll_interval = std::chrono::milliseconds(5);

const char* terminal_phase(EventKind result)
{
    switch (result)
    {
    case EventKind::Completed:
        return "Completed";
    case EventKind::Stopped:
        return "Cancelled";
    default:
        return "Failed";
    }
}

void ensure(bool valid, const char* message)
{
    if (!valid)
    {
        throw std::runtime_error(message);
    }
}

struct Lease
{
    int descriptor{-1};

    explicit Lease(int fd)
        : descriptor(fd)
    {
    }

    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;

    ~Lease()
    {
        if (descriptor >= 0)
        {
            close(descriptor);
        }
    }
};

std::string bounded_queue(const char* name)
{
    return "queue name=" + std::string(name)
           + " max-size-buffers=" + std::to_string(network_max_buffers)
           + " max-size-bytes=" + std::to_string(network_max_bytes)
           + " max-size-time=" + std::to_string(network_max_time_ns) + " ! ";
}

std::string publish_graph(const StreamOptions& options, StreamProtocol protocol)
{
    const auto sources = encoded_capture_graph(options.capture, Spec{}, true);
    if (protocol != StreamProtocol::Srt)
        throw std::invalid_argument("SRT HEVC only");
    const auto video_caps = "video/x-h265,stream-format=byte-stream,alignment=au ! ";
    const auto video_pad = "mux.sink_256 ";
    const auto audio_pad = "mux.sink_257 ";
    const auto output = "mpegtsmux name=mux alignment=7 ! ";
    const auto sink = options.direct_output
        ? "fakesink name=transport signal-handoffs=true async=false sync=false "
        : "srtsink name=transport sync=false poll-timeout=100 ";
    return sources.video + video_caps
           + "queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 ! " + video_pad
           + sources.audio + "queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 ! "
           + audio_pad + output + bounded_queue("network_queue") + sink + sources.auxiliary;
}

struct Track
{
    std::atomic<std::uint64_t> buffers{0};
    std::atomic<std::uint64_t> errors{0};
    std::atomic<bool> ready{false};
    bool check_timestamps{true};
    const char* label{"unknown"};
    GstSegment segment;
    GstClockTime last{GST_CLOCK_TIME_NONE};
    std::mutex mutex;
    std::string caps;

    Track()
    {
        gst_segment_init(&segment, GST_FORMAT_TIME);
    }

    static GstPadProbeReturn observe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        auto& track = *static_cast<Track*>(data);
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST)
        {
            // MPEG-TS muxers can send packet groups rather than individual buffers.
            track.buffers += gst_buffer_list_length(GST_PAD_PROBE_INFO_BUFFER_LIST(info));
        }
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)
        {
            auto* event = GST_PAD_PROBE_INFO_EVENT(info);
            if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS)
            {
                GstCaps* caps = nullptr;
                gst_event_parse_caps(event, &caps);
                gchar* text = gst_caps_to_string(caps);
                {
                    std::lock_guard<std::mutex> lock(track.mutex);
                    track.caps = text ? text : "";
                }
                g_free(text);
                track.ready = true;
            }
            if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT)
            {
                const GstSegment* segment = nullptr;
                gst_event_parse_segment(event, &segment);
                if (segment && segment->format == GST_FORMAT_TIME)
                {
                    track.segment = *segment;
                    track.last = GST_CLOCK_TIME_NONE;
                }
            }
        }
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        {
            const auto pts = GST_BUFFER_PTS(GST_PAD_PROBE_INFO_BUFFER(info));
            const auto running =
                GST_CLOCK_TIME_IS_VALID(pts)
                    ? gst_segment_to_running_time(&track.segment, GST_FORMAT_TIME, pts)
                    : GST_CLOCK_TIME_NONE;
            if (track.check_timestamps
                && (!GST_CLOCK_TIME_IS_VALID(running)
                    || (GST_CLOCK_TIME_IS_VALID(track.last) && running < track.last)))
            {
                const auto errors = ++track.errors;
                if (errors <= 4)
                {
                    g_printerr("media timestamp: track=%s pts=%" G_GUINT64_FORMAT
                               " running=%" G_GUINT64_FORMAT " previous=%" G_GUINT64_FORMAT
                               " segment-start=%" G_GUINT64_FORMAT "\n",
                               track.label,
                               pts,
                               running,
                               track.last,
                               track.segment.start);
                }
            }
            track.last = running;
            ++track.buffers;
        }
        return GST_PAD_PROBE_OK;
    }

    std::string caps_text()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return caps;
    }
};

void monitor(GstElement* pipeline, const char* name, const char* pad_name, Track& track)
{
    track.label = name;
    auto* element = gst_bin_get_by_name(GST_BIN(pipeline), name);
    ensure(element != nullptr, "missing stream monitor element");
    auto* pad = gst_element_get_static_pad(element, pad_name);
    gst_object_unref(element);
    ensure(pad != nullptr, "missing stream monitor pad");
    gst_pad_add_probe(pad,
                      static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER
                                                   | GST_PAD_PROBE_TYPE_BUFFER_LIST
                                                   | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM),
                      Track::observe,
                      &track,
                      nullptr);
    gst_object_unref(pad);
}
} // namespace

struct GstStream::Impl
{
    StreamOptions options;
    StreamProtocol protocol;
    std::thread::id owner{std::this_thread::get_id()};
    std::thread worker;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> force_abort{false};
    std::atomic<bool> finished{true};
    mutable std::mutex mutex;
    StreamSnapshot state;
    std::shared_ptr<SpeechCapture> speech;
    std::deque<Event> events;

    explicit Impl(StreamOptions value)
        : options(std::move(value)),
          protocol(validate_stream_options(options))
    {
        if (!options.capture.video_bitrate_bps && options.capture.shared_video)
        {
            options.capture.video_bitrate_bps = options.capture.shared_video->recording_bitrate();
        }
    }

    void check() const
    {
        ensure(owner == std::this_thread::get_id(), "wrong stream control thread");
    }

    void emit(const Operation& operation, EventKind kind, const std::string& detail)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (events.size() >= 8)
        {
            std::terminate();
        }
        events.push_back({operation, kind, detail.substr(0, 512)});
    }

    struct Session
    {
        Impl& self;
        Operation operation;
        unsigned duration;
        GstElement* pipeline{nullptr};
        GstBus* bus{nullptr};
        GstElement* queue{nullptr};
        NetworkQueueWatchdog queue_watchdog;
        Track video;
        Track audio;
        Track transport;
        Clock::time_point startup{Clock::now()};
        Clock::time_point began{};
        Clock::time_point last_video{startup};
        Clock::time_point last_audio{startup};
        Clock::time_point drain_deadline{};
        std::optional<Clock::time_point> tail_deadline;
        std::uint64_t previous_video{0};
        std::uint64_t previous_audio{0};
        std::uint64_t warnings{0};
        Clock::time_point network_sampled{};
        StreamNetworkSnapshot network;
        bool started{false};
        bool draining{false};
        bool stopping{false}, eos_seen{false}, tail_settled{false};
        bool done{false};
        EventKind result{EventKind::Failed};
        std::string detail{"stream stopped without completion"};
        std::string clock_name;

        Session(Impl& value, Operation op, unsigned ms)
            : self(value),
              operation(std::move(op)),
              duration(ms)
        {
        }

        ~Session()
        {
            if (pipeline)
            {
                gst_element_set_state(pipeline, GST_STATE_NULL);
                if (self.speech)
                {
                    self.speech->abort();
                }
            }
            if (queue)
            {
                gst_object_unref(queue);
            }
            if (bus)
            {
                gst_object_unref(bus);
            }
            if (pipeline)
            {
                gst_object_unref(pipeline);
            }
        }

        void prepare()
        {
            const bool publish = self.options.direction == StreamDirection::Publish;
            // SRT carries the sender PTS. Avoid remapping those timestamps through
            // PCR clock recovery, which can move decoded audio backwards.
            const auto timing = SrtTiming::PreservePts;
            const auto graph = publish
                                   ? publish_graph(self.options, self.protocol)
                                   : build_pull_graph(self.options, self.protocol, false, timing);
            GError* error = nullptr;
            pipeline = gst_parse_launch(graph.c_str(), &error);
            if (error)
            {
                g_error_free(error);
                throw std::runtime_error("required stream graph or plugin unavailable");
            }
            ensure(pipeline && GST_IS_PIPELINE(pipeline), "invalid stream pipeline");
            auto* endpoint = gst_bin_get_by_name(GST_BIN(pipeline), "transport");
            ensure(endpoint != nullptr, "missing stream transport");
            if (publish && self.options.direct_output) {
                // Bounded wait on isolated TS sink to absorb bursts from a single access unit.
                int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
                ensure(fd >= 0, "cannot create local TS socket");
                int capacity = 1024 * 1024;
                timeval sendTimeout{0, 4000};
                ensure(!setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&sendTimeout,sizeof(sendTimeout)), "TS send timeout");
                if (setsockopt(fd, SOL_SOCKET, SO_SNDBUFFORCE, &capacity, sizeof(capacity)) < 0)
                    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &capacity, sizeof(capacity));
                g_signal_connect_data(endpoint, "handoff", G_CALLBACK(+[](GstElement*, GstBuffer* buf,
                        GstPad*, gpointer data) {
                    sockaddr_un dst{};
                    dst.sun_family = AF_UNIX;
                    strcpy(dst.sun_path, "/run/rk3576-srt/input");
                    GstMapInfo map{};
                    if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
                        const auto sent = sendto(GPOINTER_TO_INT(data), map.data, map.size,
                            MSG_NOSIGNAL, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
                        if (sent < 0 && errno == EAGAIN) {
                            static std::atomic<unsigned> drops{0};
                            if (++drops % 100 == 1) g_warning("TS local overflow count=%u",drops.load());
                        }
                        gst_buffer_unmap(buf, &map);
                    }
                }), GINT_TO_POINTER(fd), +[](gpointer data, GClosure*) {
                    close(GPOINTER_TO_INT(data));
                }, GConnectFlags(0));
            } else {
                g_object_set(endpoint, "uri", self.options.endpoint.c_str(), nullptr);
                // The URI resets SRT options, so apply the polling bound last.
                g_object_set(endpoint, "poll-timeout", 100, nullptr);
            }
            gst_object_unref(endpoint);
            if (publish)
            {
                configure_capture_sources(pipeline, self.options.capture);
                auto* parser = gst_bin_get_by_name(GST_BIN(pipeline), "vparse");
                const bool repeat_parameters = repeat_video_parameters(parser);
                if (parser)
                {
                    gst_object_unref(parser);
                }
                ensure(repeat_parameters, "Video parameter repetition unavailable");
                attach_speech_branch(pipeline, self.speech);
                queue = gst_bin_get_by_name(GST_BIN(pipeline), "network_queue");
                monitor(pipeline, "vparse", "src", video);
                monitor(pipeline, "aparse", "src", audio);
                monitor(pipeline, "network_queue", "src", transport);
            }
            else
            {
                monitor(pipeline, "video", "sink", video);
                monitor(pipeline, "audio", "sink", audio);
                monitor(pipeline, "transport", "src", transport);
            }
            if (self.options.local_playback)
            {
                auto* audio_sink = gst_bin_get_by_name(GST_BIN(pipeline), "audio");
                ensure(audio_sink != nullptr, "missing playback audio sink");
                g_object_set(audio_sink,
                             "device",
                             "alsa_output.platform-es8388-sound.HiFi__hw_rockchipes8388__sink",
                             nullptr);
                gst_object_unref(audio_sink);
            }
            transport.check_timestamps = false;
            threads::bind_tasks(pipeline, threads::Role::Network);
            bus = gst_element_get_bus(pipeline);
            ensure(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                   "stream PLAYING failed");
        }

        bool ready_for_playback() const
        {
            if (!self.options.local_playback)
            {
                return true;
            }
            GstState state = GST_STATE_NULL;
            gst_element_get_state(pipeline, &state, nullptr, 0);
            return state == GST_STATE_PLAYING;
        }

        void update_progress()
        {
            const auto now = Clock::now();
            if (now - network_sampled >= std::chrono::milliseconds(250))
            {
                network = observe_stream_network(
                    pipeline, self.options.direction == StreamDirection::Publish);
                network_sampled = now;
            }
            if (video.buffers != previous_video)
            {
                previous_video = video.buffers;
                last_video = now;
            }
            if (audio.buffers != previous_audio)
            {
                previous_audio = audio.buffers;
                last_audio = now;
            }
            if (!started && video.ready && audio.ready && video.buffers && audio.buffers
                && transport.buffers && ready_for_playback())
            {
                started = true;
                began = now;
                self.emit(operation,
                          EventKind::Started,
                          "local media progress; remote presentation unknown");
            }
            if (started)
            {
                auto* clock = gst_element_get_clock(pipeline);
                if (clock)
                {
                    clock_name = G_OBJECT_TYPE_NAME(clock);
                    gst_object_unref(clock);
                }
            }
            std::lock_guard<std::mutex> lock(self.mutex);
            self.state.clock = clock_name;
            self.state.stop_drained = eos_seen;
            self.state.tail_settled = tail_settled;
            self.state.phase = "Preparing";
            if (tail_deadline)
            {
                self.state.phase = "Settling";
            }
            else if (draining)
            {
                self.state.phase = "Draining";
            }
            else if (started)
            {
                self.state.phase = "Running";
            }
            self.state.video_buffers = video.buffers;
            self.state.audio_buffers = audio.buffers;
            self.state.transport_buffers = transport.buffers;
            self.state.timestamp_errors = video.errors + audio.errors;
            self.state.video_caps = video.caps_text();
            self.state.audio_caps = audio.caps_text();
            self.state.warnings = warnings;
            self.state.network = network;
        }

        void read_bus()
        {
            for (unsigned i = 0; i < 128; ++i)
            {
                auto* message = gst_bus_pop(bus);
                if (!message)
                {
                    break;
                }
                const auto type = GST_MESSAGE_TYPE(message);
                const auto diagnostic = media_diagnostic(message);
                gst_message_unref(message);
                if (type == GST_MESSAGE_LATENCY)
                {
                    gst_bin_recalculate_latency(GST_BIN(pipeline));
                }
                if (type == GST_MESSAGE_ERROR)
                {
                    {
                        std::lock_guard<std::mutex> lock(self.mutex);
                        self.state.last_error = diagnostic;
                    }
                    throw std::runtime_error("stream bus error: factory=" + diagnostic.factory
                                             + ", domain=" + diagnostic.domain
                                             + ", code=" + std::to_string(diagnostic.code));
                }
                if (type == GST_MESSAGE_WARNING)
                {
                    ++warnings;
                    std::lock_guard<std::mutex> lock(self.mutex);
                    self.state.last_warning = diagnostic;
                }
                if (type == GST_MESSAGE_EOS)
                {
                    ensure(started, "EOS before both media tracks progressed");
                    eos_seen = true;
                    if (self.options.direction == StreamDirection::Publish)
                    {
                        draining = true;
                        if (!tail_deadline)
                        {
                            tail_deadline = Clock::now() + srt_tail_grace;
                        }
                        continue;
                    }
                    tail_settled = true;
                    result = stopping ? EventKind::Stopped : EventKind::Completed;
                    detail = "local pipeline EOS; remote presentation unknown";
                    done = true;
                    break;
                }
            }
        }

        void check_limits()
        {
            const auto now = Clock::now();
            if (!started && now - startup >= startup_timeout)
            {
                throw std::runtime_error("stream startup progress deadline exceeded");
            }
            if (draining && !tail_deadline && now >= drain_deadline && !done)
            {
                throw std::runtime_error("stream EOS drain deadline exceeded");
            }
            if (started && !draining
                && (now - last_video >= progress_timeout || now - last_audio >= progress_timeout))
            {
                throw std::runtime_error("media progress stalled");
            }
            if (queue)
            {
                guint bytes = 0, buffers = 0;
                guint64 time = 0;
                g_object_get(queue,
                             "current-level-bytes",
                             &bytes,
                             "current-level-buffers",
                             &buffers,
                             "current-level-time",
                             &time,
                             nullptr);
                const bool full = bytes >= network_max_bytes || buffers >= network_max_buffers
                                  || time >= network_max_time_ns;
                if (queue_watchdog.congested(full, now))
                {
                    throw std::runtime_error(
                        "network backpressure limit reached; restart at fresh keyframe required");
                }
            }
        }

        void finish_window()
        {
            if (self.options.continuous || !started || draining
                || Clock::now() < began + std::chrono::milliseconds(duration))
            {
                return;
            }
            draining = true;
            self.emit(operation, EventKind::Finalizing, "stream window ended");
            if (self.options.direction == StreamDirection::Pull)
            {
                result = EventKind::Completed;
                detail = "decoded observation window completed";
                done = true;
                return;
            }
            drain_deadline = Clock::now() + drain_timeout;
            seal_media_inputs(pipeline);
            ensure(gst_element_send_event(pipeline, gst_event_new_eos()), "publish EOS rejected");
        }

        void execute()
        {
            prepare();
            while (!done)
            {
                if (self.force_abort
                    || (self.cancelled
                        && (!self.options.graceful_stop || !started
                            || self.options.direction != StreamDirection::Publish)))
                {
                    result = EventKind::Stopped;
                    detail = "stream cancelled without drain";
                    break;
                }
                if (self.cancelled && !draining)
                {
                    stopping = draining = true;
                    drain_deadline = Clock::now() + drain_timeout;
                    self.emit(operation, EventKind::Finalizing, "user stop; draining local media");
                    seal_media_inputs(pipeline);
                    ensure(gst_element_send_event(pipeline, gst_event_new_eos()),
                           "publish stop EOS rejected");
                }
                update_progress();
                read_bus();
                if (tail_deadline && Clock::now() >= *tail_deadline)
                {
                    tail_settled = true;
                    result = stopping ? EventKind::Stopped : EventKind::Completed;
                    detail = "local EOS; SRT tail grace elapsed; remote presentation unknown";
                    done = true;
                }
                if (done)
                {
                    break;
                }
                check_limits();
                if (!done)
                {
                    finish_window();
                }
                std::this_thread::sleep_for(poll_interval);
            }
            update_progress();
        }
    };

    void run(Operation operation, Spec spec)
    {
        EventKind result = EventKind::Failed;
        std::string detail;
        try
        {
            Lease camera(options.direction == StreamDirection::Publish
                             ? acquire_camera_lease(options.capture)
                             : -1);
            Session session(*this, operation, spec.duration_ms);
            session.execute();
            result = session.result;
            detail = session.detail;
        }
        catch (const std::exception& error)
        {
            detail = error.what();
        }
        // Session 已析构并切到 NULL，之后才向控制层交付终态。
        {
            std::lock_guard<std::mutex> lock(mutex);
            state.phase = terminal_phase(result);
            state.detail = detail;
            if (cancelled && options.graceful_stop)
            {
                state.stop_detail = detail;
            }
        }
        emit(operation, result, detail);
        finished = true;
    }
};

GstStream::GstStream(StreamOptions options)
    : impl_(new Impl(std::move(options)))
{
#if !RKROBOT_ENABLE_K7_CAPTURE
    ensure(impl_->options.capture.input != RecordingInput::K7Imx415,
           "K7 streaming disabled in this build");
#endif
    GError* error = nullptr;
    if (!gst_init_check(nullptr, nullptr, &error))
    {
        if (error)
        {
            g_error_free(error);
        }
        throw std::runtime_error("GStreamer initialization failed");
    }
    ensure_mpp_color_backend();
    if (impl_->options.capture.speech_denoise)
    {
        register_speech_filter();
    }
}

GstStream::~GstStream()
{
    impl_->force_abort = true;
    impl_->cancelled = true;
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
}

bool GstStream::supports_spec(const Spec& spec) const
{
    const Spec defaults;
    return (impl_->options.continuous ? spec.duration_ms == 0
                                      : spec.duration_ms >= 500 && spec.duration_ms <= 20000)
           && spec.video_buffers == defaults.video_buffers
           && spec.audio_buffers == defaults.audio_buffers;
}

bool GstStream::start(const Operation& operation, const Spec& spec)
{
    impl_->check();
    if (!impl_->finished || !supports_spec(spec))
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->events.empty())
        {
            return false;
        }
    }
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->speech =
            impl_->options.capture.speech_vad ? std::make_shared<SpeechCapture>() : nullptr;
        impl_->state = {};
        impl_->state.operation = operation;
        impl_->state.local_playback = impl_->options.local_playback;
    }
    impl_->finished = false;
    impl_->cancelled = false;
    impl_->force_abort = false;
    try
    {
        impl_->worker = std::thread(
            [this, operation, spec]
            {
                threads::apply(threads::Role::Network);
                impl_->run(operation, spec);
            });
    }
    catch (...)
    {
        impl_->finished = true;
        return false;
    }
    return true;
}

void GstStream::cancel(const Operation& operation)
{
    impl_->check();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->state.operation == operation)
    {
        impl_->cancelled = true;
    }
}

std::vector<Event> GstStream::poll()
{
    impl_->check();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->finished && !impl_->events.empty()
        && impl_->events.back().kind != EventKind::Started
        && impl_->events.back().kind != EventKind::Finalizing)
    {
        return {};
    }
    std::vector<Event> events(impl_->events.begin(), impl_->events.end());
    impl_->events.clear();
    return events;
}

std::string GstStream::backend_name() const
{
    return stream_backend_name(impl_->options);
}

StreamSnapshot GstStream::snapshot() const
{
    impl_->check();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto result = impl_->state;
    result.speech = impl_->speech ? impl_->speech->snapshot() : SpeechSnapshot{};
    return result;
}
} // namespace rkrobot
