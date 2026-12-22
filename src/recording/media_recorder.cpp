#include "gst_thread_policy.hpp"
#include "thread_policy.hpp"
#include "media_input_gate.hpp"
#include "gst_encoded_consumer_limit.hpp"
#include "recording_segments.hpp"
#include <system_error>
#include "shared_video_source.hpp"
#include "gst_mpp_backend.hpp"
#include "media_recorder.hpp"
#include "media_capture.hpp"
#include "gst_speech_filter.hpp"
#include "gst_speech_branch.hpp"
#include <gst/gst.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <linux/videodev2.h>
#include <cstring>
#include <unistd.h>
#include <atomic>
#include <cctype>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace rkrobot
{
namespace
{
void ensure(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

struct Fd
{
    int descriptor{-1};

    explicit Fd(int fd = -1)
        : descriptor(fd)
    {
    }

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    ~Fd()
    {
        if (descriptor >= 0)
        {
            close(descriptor);
        }
    }
};

struct Context
{
    GMainContext* value{g_main_context_new()};

    Context()
    {
        g_main_context_push_thread_default(value);
    }

    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    ~Context()
    {
        g_main_context_pop_thread_default(value);
        g_main_context_unref(value);
    }
};
} // namespace

struct GstRecorder::Impl
{
    enum Gate
    {
        Open,
        Cancelled,
        Publishing,
        Published
    };

    struct Track
    {
        std::atomic<std::uint64_t> count{0};
        std::atomic<std::uint64_t> bad_pts{0};
        std::atomic<bool> caps{false};
        std::atomic<bool> segment_seen{false};
        std::atomic<bool> eos{false};
        GstSegment segment;
        GstClockTime last{GST_CLOCK_TIME_NONE}, last_end{GST_CLOCK_TIME_NONE};
        GstClockTime expected_end{GST_CLOCK_TIME_NONE};
        const bool continuity;
        std::atomic<std::uint64_t> gaps{0}, missing_samples{0};

        explicit Track(bool monitor_continuity = false)
            : continuity(monitor_continuity)
        {
            gst_segment_init(&segment, GST_FORMAT_TIME);
        }

        void reset()
        {
            count = 0;
            bad_pts = 0;
            caps = false;
            segment_seen = false;
            eos = false;
            last = last_end = GST_CLOCK_TIME_NONE;
            expected_end = GST_CLOCK_TIME_NONE;
            gaps = 0;
            missing_samples = 0;
            gst_segment_init(&segment, GST_FORMAT_TIME);
        }
    } video, audio, encoded_video, encoded_audio, preview_track, raw_audio{true};

    Fd directory;
    RecorderOptions options;
    std::thread::id owner{std::this_thread::get_id()};
    std::thread worker;
    std::atomic<bool> finished{true};
    std::atomic<int> gate{Open};
    std::atomic<int> preview_request{-1};
    std::atomic<bool> stop_requested{false};
    mutable std::mutex mutex;
    RecordingSnapshot state;
    std::shared_ptr<SpeechCapture> speech;
    std::deque<Event> events;

    Impl(const std::string& path, RecorderOptions o)
        : directory(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)),
          options(o)
    {
        if (!options.capture.video_bitrate_bps && options.capture.shared_video)
        {
            options.capture.video_bitrate_bps = options.capture.shared_video->recording_bitrate();
        }
        struct stat st = {};
        ensure(directory.descriptor >= 0 && fstat(directory.descriptor, &st) == 0
                   && st.st_uid == getuid() && (st.st_mode & 0077) == 0,
               "artifact directory must exist, owned, private and not a symlink");
        ensure(o.preview_delay_us <= 200000 && o.finalization_timeout_ms >= 100
                   && o.finalization_timeout_ms <= 10000,
               "invalid recorder options");
        validate_recording_storage(options.storage);
    }

    void check() const
    {
        ensure(owner == std::this_thread::get_id(), "wrong recorder control thread");
    }

    void failure(const std::string& reason)
    {
        std::lock_guard<std::mutex> lock(mutex);
        state.failure_reason = reason;
    }

    void cleanup_state(const std::string& value)
    {
        std::lock_guard<std::mutex> lock(mutex);
        state.partial_cleanup = value;
    }

    void discard_partial(const std::string& name, const struct stat& owned)
    {
        struct stat current
        {
        };

        if (fstatat(directory.descriptor, name.c_str(), &current, AT_SYMLINK_NOFOLLOW) != 0)
        {
            cleanup_state(errno == ENOENT ? "none" : "reconcile");
            return;
        }
        if (current.st_dev != owned.st_dev || current.st_ino != owned.st_ino)
        {
            cleanup_state("reconcile");
            return;
        }
        const bool removed = unlinkat(directory.descriptor, name.c_str(), 0) == 0;
        cleanup_state(removed && fsync(directory.descriptor) == 0 ? "removed" : "reconcile");
    }

    static void ensure_storage(bool valid, const char* message)
    {
        if (!valid)
        {
            throw std::system_error(errno, std::generic_category(), message);
        }
    }

    void phase(const std::string& value, const std::string& detail = {})
    {
        std::lock_guard<std::mutex> lock(mutex);
        state.phase = value;
        state.detail = detail;
    }

    void emit(const Operation& op,
              EventKind kind,
              const std::string& detail = {},
              bool committed = false,
              const std::string& artifact = {})
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (events.size() >= 8)
        {
            std::terminate();
        }
        events.push_back({op, kind, detail.substr(0, 512), committed, artifact});
    }

    static GstPadProbeReturn observe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        auto& t = *static_cast<Track*>(data);
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)
        {
            auto* event = GST_PAD_PROBE_INFO_EVENT(info);
            if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS)
            {
                t.caps = true;
            }
            else if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT)
            {
                const GstSegment* segment = nullptr;
                gst_event_parse_segment(event, &segment);
                if (segment && segment->format == GST_FORMAT_TIME)
                {
                    t.segment = *segment;
                    t.segment_seen = true;
                }
            }
            else if (GST_EVENT_TYPE(event) == GST_EVENT_EOS)
            {
                t.eos = true;
            }
        }
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        {
            const auto pts = GST_BUFFER_PTS(GST_PAD_PROBE_INFO_BUFFER(info));
            const auto running = t.segment_seen && GST_CLOCK_TIME_IS_VALID(pts)
                                     ? gst_segment_to_running_time(&t.segment, GST_FORMAT_TIME, pts)
                                     : GST_CLOCK_TIME_NONE;
            if (!GST_CLOCK_TIME_IS_VALID(running)
                || (GST_CLOCK_TIME_IS_VALID(t.last) && running < t.last))
            {
                ++t.bad_pts;
            }
            if (t.continuity && GST_CLOCK_TIME_IS_VALID(running))
            {
                const auto duration = GST_BUFFER_DURATION(GST_PAD_PROBE_INFO_BUFFER(info));
                if (GST_CLOCK_TIME_IS_VALID(t.expected_end) && running > t.expected_end
                    && running - t.expected_end > GST_MSECOND)
                {
                    ++t.gaps;
                    t.missing_samples +=
                        gst_util_uint64_scale(running - t.expected_end, 48000, GST_SECOND);
                }
                t.expected_end =
                    GST_CLOCK_TIME_IS_VALID(duration) && duration < GST_CLOCK_TIME_NONE - running
                        ? running + duration
                        : GST_CLOCK_TIME_NONE;
                if (!GST_CLOCK_TIME_IS_VALID(duration))
                {
                    ++t.bad_pts;
                }
            }
            const auto duration = GST_BUFFER_DURATION(GST_PAD_PROBE_INFO_BUFFER(info));
            t.last_end = GST_CLOCK_TIME_IS_VALID(running) && GST_CLOCK_TIME_IS_VALID(duration)
                                 && duration < GST_CLOCK_TIME_NONE - running
                             ? running + duration
                             : running;
            t.last = running;
            ++t.count;
        }
        return GST_PAD_PROBE_OK;
    }

    static void
    monitor(GstElement* pipeline, const char* element, const char* pad_name, Track& track)
    {
        auto* e = gst_bin_get_by_name(GST_BIN(pipeline), element);
        ensure(e != nullptr, "missing monitored element");
        auto* pad = gst_element_get_static_pad(e, pad_name);
        gst_object_unref(e);
        ensure(pad != nullptr, "missing monitored pad");
        gst_pad_add_probe(pad,
                          static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER
                                                       | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM),
                          observe,
                          &track,
                          nullptr);
        gst_object_unref(pad);
    }

    struct Run
    {
        Impl& self;
        Operation op;
        GstElement* pipeline{nullptr};
        GstElement* tee{nullptr};
        GstElement* branch{nullptr}; // Owned by pipeline once added.
        GstPad* tee_pad{nullptr};
        GstPad* branch_pad{nullptr};
        GstBus* bus{nullptr};
        GMainLoop* loop{nullptr};
        gulong blocker{0};
        std::atomic<bool> blocked{false};
        bool changing{false};
        bool attaching{false};
        bool started{false};
        bool finalizing{false};
        bool eos_requested{false};
        unsigned duration_ms{0};
        Clock::time_point recording_started{};
        Clock::time_point startup_deadline{Clock::now() + std::chrono::seconds(5)};
        EventKind result{EventKind::Failed};
        std::string detail{"unexpected recorder exit"};
        int file_fd{-1};
        RecordingStorageGuard* storage{nullptr};
        RecordingSegments* segments{nullptr};
        std::uint64_t observed_video{0};
        Clock::time_point progress_deadline{Clock::now() + std::chrono::seconds(8)};
        std::atomic<bool> storage_error_posted{false};
        Clock::time_point branch_deadline{};
        Clock::time_point finalize_deadline{};
        Clock::time_point watchdog{Clock::now() + std::chrono::seconds(70)};

        Run(Impl& s, Operation operation)
            : self(s),
              op(std::move(operation))
        {
        }

        static GstPadProbeReturn guard_file_write(GstPad*, GstPadProbeInfo* info, gpointer data)
        {
            auto& run = *static_cast<Run*>(data);
            std::uint64_t bytes = 0;
            if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST)
            {
                auto* list = GST_PAD_PROBE_INFO_BUFFER_LIST(info);
                for (guint i = 0; i < gst_buffer_list_length(list); ++i)
                {
                    const auto size = gst_buffer_get_size(gst_buffer_list_get(list, i));
                    if (size > UINT64_MAX - bytes)
                    {
                        bytes = UINT64_MAX;
                        break;
                    }
                    bytes += size;
                }
            }
            else
            {
                bytes = gst_buffer_get_size(GST_PAD_PROBE_INFO_BUFFER(info));
            }
            auto failure = run.segments ? run.segments->check_write(bytes)
                                        : run.storage->check_write(run.file_fd, bytes);
            if (!run.segments && failure == RecordingStorageFailure::None)
                failure = run.storage->schedule_writeback(run.file_fd);
            if (failure == RecordingStorageFailure::None)
            {
                return GST_PAD_PROBE_OK;
            }
            if (!run.storage_error_posted.exchange(true))
            {
                auto* sink = gst_bin_get_by_name(GST_BIN(run.pipeline), "record_file");
                auto* error = g_error_new_literal(GST_RESOURCE_ERROR,
                                                  GST_RESOURCE_ERROR_WRITE,
                                                  recording_storage_reason(failure));
                gst_element_post_message(sink,
                                         gst_message_new_error(GST_OBJECT(sink), error, nullptr));
                g_error_free(error);
                gst_object_unref(sink);
            }
            return GST_PAD_PROBE_DROP;
        }

        ~Run()
        {
            if (blocker && tee_pad)
            {
                gst_pad_remove_probe(tee_pad, blocker);
                blocker = 0;
            }
            if (pipeline)
            {
                gst_element_set_state(pipeline, GST_STATE_NULL);
                if (self.speech)
                {
                    self.speech->abort();
                }
            }
            clear_branch();
            if (tee)
            {
                gst_object_unref(tee);
            }
            if (bus)
            {
                gst_object_unref(bus);
            }
            if (pipeline)
            {
                gst_object_unref(pipeline);
            }
            if (loop)
            {
                g_main_loop_unref(loop);
            }
        }

        void clear_branch()
        {
            if (tee_pad && branch_pad && gst_pad_is_linked(tee_pad))
            {
                gst_pad_unlink(tee_pad, branch_pad);
            }
            if (blocker && tee_pad)
            {
                gst_pad_remove_probe(tee_pad, blocker);
            }
            blocker = 0;
            if (tee_pad)
            {
                gst_element_release_request_pad(tee, tee_pad);
                gst_object_unref(tee_pad);
                tee_pad = nullptr;
            }
            if (branch_pad)
            {
                gst_object_unref(branch_pad);
                branch_pad = nullptr;
            }
            if (branch)
            {
                gst_element_set_state(branch, GST_STATE_NULL);
                gst_bin_remove(GST_BIN(pipeline), branch);
                branch = nullptr;
            }
            changing = false;
        }

        static GstPadProbeReturn idle(GstPad*, GstPadProbeInfo*, gpointer data)
        {
            static_cast<std::atomic<bool>*>(data)->store(true);
            return GST_PAD_PROBE_OK;
        }

        void prepare_preview_branch()
        {
            GError* error = nullptr;
            const std::string description =
                "queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 "
                "leaky=downstream ! identity sleep-time="
                + std::to_string(self.options.preview_delay_us)
                + " ! fakesink name=preview_sink sync=false async=false";
            branch = gst_parse_bin_from_description(description.c_str(), TRUE, &error);
            if (error)
            {
                g_error_free(error);
                if (branch)
                {
                    gst_object_unref(branch);
                }
                branch = nullptr;
                throw std::runtime_error("preview preparation failed");
            }
            ensure(branch != nullptr, "preview bin preparation failed");
            if (!gst_bin_add(GST_BIN(pipeline), branch))
            {
                gst_object_unref(branch);
                branch = nullptr;
                throw std::runtime_error("preview bin add failed");
            }
            branch_pad = gst_element_get_static_pad(branch, "sink");
            auto* t = gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(tee), "src_%u");
            tee_pad = gst_element_request_pad(tee, t, nullptr, nullptr);
            ensure(tee_pad && branch_pad, "preview request pad failed");
            monitor(branch, "preview_sink", "sink", self.preview_track);
        }

        void finish_preview_change()
        {
            if (attaching)
            {
                ensure(gst_pad_link(tee_pad, branch_pad) == GST_PAD_LINK_OK, "preview link failed");
                ensure(gst_element_sync_state_with_parent(branch), "preview state failed");
                gst_pad_remove_probe(tee_pad, blocker);
                blocker = 0;
                changing = false;
            }
            else
            {
                // Only this disposable preview branch is stopped; no global EOS/flush.
                clear_branch();
            }
            {
                std::lock_guard<std::mutex> lock(self.mutex);
                self.state.preview_attached = branch != nullptr;
                ++self.state.preview_changes;
            }
            self.preview_request = -1;
        }

        void abort_preview_change()
        {
            if (attaching)
            {
                clear_branch();
            }
            else
            {
                gst_pad_remove_probe(tee_pad, blocker);
                blocker = 0;
                changing = false;
            }
            {
                std::lock_guard<std::mutex> lock(self.mutex);
                self.state.detail = "preview pad blocking timed out";
            }
            self.preview_request = -1;
        }

        void preview_step()
        {
            const auto requested = self.preview_request.load();
            if (!changing && requested != -1)
            {
                if ((requested == 1) == (branch != nullptr))
                {
                    self.preview_request = -1;
                    return;
                }
                attaching = requested == 1;
                if (attaching)
                {
                    prepare_preview_branch();
                }
                blocked = false;
                blocker =
                    gst_pad_add_probe(tee_pad, GST_PAD_PROBE_TYPE_IDLE, idle, &blocked, nullptr);
                changing = true;
                branch_deadline = Clock::now() + std::chrono::milliseconds(500);
            }
            if (!changing)
            {
                return;
            }
            if (blocked)
            {
                finish_preview_change();
            }
            else if (Clock::now() >= branch_deadline)
            {
                abort_preview_change();
            }
        }

        void prepare_pipeline(const Spec& spec, GMainContext* context)
        {
            loop = g_main_loop_new(context, FALSE);
            duration_ms = spec.duration_ms;
            auto graph = recording_graph(self.options.capture,
                                         spec,
                                         file_fd,
                                         self.options.fault == RecordingFault::StreamError,
                                         segments != nullptr);
            if (segments)
            {
                const auto output = graph.find("mux.video_0");
                ensure(output != std::string::npos, "segmented video pad missing");
                graph.replace(output, std::strlen("mux.video_0"), "mux.video");
                const auto tail =
                    graph.find("mp4mux name=mux ! fdsink name=record_file sync=false fd=");
                ensure(tail != std::string::npos, "segmented mux boundary missing");
                graph.resize(tail);
                graph += "splitmuxsink name=mux async-finalize=false max-files=0 "
                         "max-size-bytes=33554432 send-keyframe-requests=false max-size-time="
                         + std::to_string(std::uint64_t(self.options.segment_ms) * GST_MSECOND);
            }
            GError* error = nullptr;
            pipeline = gst_parse_launch(graph.c_str(), &error);
            if (error)
            {
                detail = error->message;
                g_error_free(error);
                throw std::runtime_error(detail);
            }
            ensure(pipeline && GST_IS_PIPELINE(pipeline), "recording graph invalid");
            GstElement* file_sink = nullptr;
            if (segments)
            {
                auto* mux = gst_bin_get_by_name(GST_BIN(pipeline), "mux");
                file_sink = gst_element_factory_make("fdsink", "record_file");
                ensure(mux && file_sink, "segmented sink unavailable");
                gst_object_ref_sink(file_sink);
                g_object_set(file_sink, "sync", FALSE, "async", FALSE, nullptr);
                g_object_set(mux, "sink", file_sink, nullptr);
                segments->attach(mux, file_sink);
                gst_object_unref(mux);
            }
            else
            {
                file_sink = gst_bin_get_by_name(GST_BIN(pipeline), "record_file");
            }
            ensure(file_sink != nullptr && (storage || segments),
                   "recording storage guard missing");
            auto* file_pad = gst_element_get_static_pad(file_sink, "sink");
            gst_pad_add_probe(file_pad,
                              static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER
                                                           | GST_PAD_PROBE_TYPE_BUFFER_LIST),
                              guard_file_write,
                              this,
                              nullptr);
            gst_object_unref(file_pad);
            gst_object_unref(file_sink);
            configure_capture_sources(pipeline, self.options.capture);
            attach_speech_branch(pipeline, self.speech);
            tee = gst_bin_get_by_name(GST_BIN(pipeline), "vraw");
            threads::bind_tasks(pipeline, threads::Role::Storage);
            bus = gst_element_get_bus(pipeline);
            monitor(pipeline, "vraw", "sink", self.video);
            monitor(pipeline, "araw", "src", self.audio);
            if (self.options.capture.shared_audio || self.options.capture.network_audio)
            {
                // Observe before audiorate: filling a gap must not hide an input loss.
                monitor(pipeline, "microphone", "src", self.raw_audio);
            }
            monitor(pipeline, "vparse", "src", self.encoded_video);
            monitor(pipeline, "aparse", "src", self.encoded_audio);
        }

        void execute_pipeline(GMainContext* context)
        {
            auto* timer = g_timeout_source_new(5);
            g_source_set_callback(timer, Run::tick, this, nullptr);
            g_source_attach(timer, context);
            if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
            {
                detail = "recording PLAYING failed";
            }
            else
            {
                g_main_loop_run(loop);
            }
            g_source_destroy(timer);
            g_source_unref(timer);
        }

        // 这里只编排阶段；流状态、总线消息、资源限制分别处理。
        void update_recording_progress()
        {
            if (!started && self.encoded_video.count && self.encoded_audio.count
                && self.encoded_video.caps && self.encoded_audio.caps
                && self.encoded_video.segment_seen && self.encoded_audio.segment_seen)
            {
                started = true;
                recording_started = Clock::now();
                auto* clock = gst_element_get_clock(pipeline);
                if (clock)
                {
                    std::lock_guard<std::mutex> lock(self.mutex);
                    self.state.clock = GST_OBJECT_NAME(clock);
                    gst_object_unref(clock);
                }
                self.phase("Recording");
                self.emit(op, EventKind::Started, "Video and AAC buffers observed");
            }
            if (!finalizing && self.video.eos && self.audio.eos)
            {
                finalizing = true;
                finalize_deadline =
                    Clock::now() + std::chrono::milliseconds(self.options.finalization_timeout_ms);
                self.phase("Finalizing");
                self.emit(
                    op, EventKind::Finalizing, "raw sources ended; draining encoders and muxer");
            }
        }

        // 设备源持续采集，到时统一向整条管线发送 EOS，等待编码器与 muxer 排空。
        void request_timed_eos()
        {
            if ((!duration_ms && !self.stop_requested) || !started || eos_requested || finalizing)
            {
                return;
            }
            if (!self.stop_requested
                && Clock::now() < recording_started + std::chrono::milliseconds(duration_ms))
            {
                return;
            }
            seal_media_inputs(pipeline);
            ensure(gst_element_send_event(pipeline, gst_event_new_eos()), "capture EOS rejected");
            eos_requested = true;
            finalizing = true;
            finalize_deadline =
                Clock::now() + std::chrono::milliseconds(self.options.finalization_timeout_ms);
            self.phase("Finalizing");
            self.emit(op, EventKind::Finalizing, "capture stopped; draining pipeline");
        }

        void drain_bus_messages()
        {
            for (unsigned i = 0; i < 128; ++i)
            {
                auto* message = gst_bus_pop(bus);
                if (!message)
                {
                    break;
                }
                const auto type = GST_MESSAGE_TYPE(message);
                if (type == GST_MESSAGE_LATENCY)
                {
                    gst_bin_recalculate_latency(GST_BIN(pipeline));
                }
                if (type == GST_MESSAGE_ERROR)
                {
                    GError* error = nullptr;
                    gchar* debug = nullptr;
                    gst_message_parse_error(message, &error, &debug);
                    detail = error ? error->message : "recording bus error";
                    if (segments && !segments->snapshot().error.empty())
                    {
                        self.failure(segments->snapshot().error);
                    }
                    else if (storage
                             && storage->snapshot().failure != RecordingStorageFailure::None)
                    {
                        self.failure(recording_storage_reason(storage->snapshot().failure));
                    }
                    else if (is_encoded_consumer_limit(message) || is_pcm_consumer_limit(message)
                             || is_raw_consumer_limit(message))
                    {
                        self.failure("consumer_backpressure");
                    }
                    else
                    {
                        auto* source = GST_MESSAGE_SRC(message);
                        auto* factory = source && GST_IS_ELEMENT(source)
                                            ? gst_element_get_factory(GST_ELEMENT(source))
                                            : nullptr;
                        const bool file_sink =
                            factory
                            && g_str_equal(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)),
                                           "fdsink");
                        if (file_sink && error && error->domain == GST_RESOURCE_ERROR)
                        {
                            self.failure(error->code == GST_RESOURCE_ERROR_NO_SPACE_LEFT
                                             ? "storage_full"
                                             : "storage_io");
                        }
                        else
                        {
                            self.failure("backend_failure");
                        }
                    }
                    if (error)
                    {
                        g_error_free(error);
                    }
                    g_free(debug);
                    result = EventKind::Failed;
                    g_main_loop_quit(loop);
                }
                else if (type == GST_MESSAGE_EOS && self.options.fault != RecordingFault::IgnoreEos)
                {
                    if (!finalizing)
                    {
                        finalizing = true;
                        self.phase("Finalizing");
                        self.emit(op, EventKind::Finalizing);
                    }
                    result = started ? EventKind::Completed : EventKind::Failed;
                    detail =
                        started ? "muxer EOS observed" : "EOS before encoded streams progressed";
                    g_main_loop_quit(loop);
                }
                gst_message_unref(message);
                if (type == GST_MESSAGE_ERROR
                    || (type == GST_MESSAGE_EOS && self.options.fault != RecordingFault::IgnoreEos))
                {
                    break;
                }
            }
        }

        void check_recording_limits()
        {
            if (duration_ms && !started && Clock::now() >= startup_deadline)
            {
                throw std::runtime_error("capture startup progress deadline exceeded");
            }
            if (segments)
            {
                const auto state = segments->snapshot();
                {
                    std::lock_guard<std::mutex> lock(self.mutex);
                    self.state.segments_completed = state.completed;
                    self.state.retention_removed = state.removed;
                }
                ensure(state.error.empty(), state.error.c_str());
                if (self.encoded_video.count != observed_video)
                {
                    observed_video = self.encoded_video.count;
                    progress_deadline = Clock::now() + std::chrono::seconds(8);
                }
                ensure(Clock::now() < progress_deadline, "segment_progress_timeout");
                ensure(!finalizing || Clock::now() < finalize_deadline
                           || result == EventKind::Completed,
                       "segment_finalization_timeout");
                return;
            }
            struct stat st = {};
            const auto failure = storage->snapshot().failure;
            if (failure != RecordingStorageFailure::None)
            {
                self.failure(recording_storage_reason(failure));
                throw RecordingStorageError(failure);
            }
            if (fstat(file_fd, &st) != 0)
            {
                self.failure("storage_io");
                throw RecordingStorageError(RecordingStorageFailure::Io);
            }
            if (st.st_size < 0 || std::uint64_t(st.st_size) > self.options.storage.file_bytes)
            {
                self.failure("storage_file_limit");
                throw RecordingStorageError(RecordingStorageFailure::FileLimit);
            }
            if ((finalizing && Clock::now() >= finalize_deadline && result != EventKind::Completed)
                || Clock::now() >= watchdog)
            {
                throw std::runtime_error("recording EOS/drain deadline exceeded");
            }
        }

        static gboolean tick(gpointer data)
        {
            auto& run = *static_cast<Run*>(data);
            try
            {
                if (run.self.gate == Cancelled)
                {
                    run.result = EventKind::Stopped;
                    run.detail = "cancelled before artifact commit";
                    g_main_loop_quit(run.loop);
                    return G_SOURCE_CONTINUE;
                }
                run.update_recording_progress();
                run.request_timed_eos();
                if (!run.finalizing)
                {
                    run.preview_step();
                }
                run.drain_bus_messages();
                run.check_recording_limits();
            }
            catch (const std::exception& error)
            {
                run.detail = error.what();
                run.result = EventKind::Failed;
                g_main_loop_quit(run.loop);
            }
            return G_SOURCE_CONTINUE;
        }
    };

    void run_segmented(Operation op, Spec spec)
    {
        EventKind result = EventKind::Failed;
        std::string detail;
        RecordingSegments segments(
            directory.descriptor, op, options.storage, options.segment_maintenance);
        try
        {
            Fd camera_lease(acquire_camera_lease(options.capture));
            Context context;
            {
                Run run(*this, op);
                run.file_fd = 1; // graph placeholder only; custom fdsink is set by split callback.
                run.segments = &segments;
                spec.duration_ms = 0;
                run.prepare_pipeline(spec, context.value);
                run.execute_pipeline(context.value);
                result = run.result;
                detail = run.detail;
            } // NULL joins streaming callbacks before final file publication.
            segments.finish(result == EventKind::Completed, encoded_video.last_end);
        }
        catch (const std::exception& error)
        {
            detail = error.what();
            result = EventKind::Failed;
            segments.finish(false);
        }
        const auto output = segments.snapshot();
        if (!output.error.empty())
        {
            result = EventKind::Failed;
            detail = output.error;
            failure(output.error);
        }
        const bool committed = result == EventKind::Completed && output.completed > 0;
        std::string latest;
        {
            std::lock_guard<std::mutex> lock(mutex);
            state.segments_completed = output.completed;
            state.retention_removed = output.removed;
            state.segment_error = output.error;
            for (const auto& segment : output.recent)
            {
                state.segments.push_back(
                    {segment.artifact, segment.bytes, segment.start_pts, segment.end_pts});
            }
            if (!output.recent.empty())
            {
                latest = output.recent.back().artifact;
                state.artifact = latest;
            }
        }
        phase(committed ? "Ready" : "Failed", detail);
        emit(op, result, detail, committed, committed ? latest : "");
        finished = true;
    }

    void run(Operation op, Spec spec)
    {
        if (options.segment_ms)
        {
            run_segmented(op, spec);
            return;
        }
        EventKind result = EventKind::Failed;
        std::string detail;
        bool committed = false;
        bool partial_owned = false;
        RecordingStorageGuard storage(directory.descriptor, options.storage);

        struct stat partial_identity
        {
        };

        const std::string filename = "recording-" + op.epoch + "-" + std::to_string(op.task) + "-"
                                     + std::to_string(op.generation) + ".mp4";
        const std::string partial = filename + ".partial";
        try
        {
            storage.begin();
            for (const auto* factory : recording_factories(options.capture.input))
            {
                auto* element_factory = gst_element_factory_find(factory);
                ensure(element_factory != nullptr, factory);
                gst_object_unref(element_factory);
            }
            Fd camera_lease(acquire_camera_lease(options.capture));
            struct stat st = {};
            ensure(fstatat(directory.descriptor, filename.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0
                       && errno == ENOENT,
                   "final artifact already exists");
            Fd file(openat(directory.descriptor,
                           partial.c_str(),
                           O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                           0600));
            ensure_storage(file.descriptor >= 0, "partial artifact creation failed");
            partial_owned = true;
            ensure_storage(fstat(file.descriptor, &partial_identity) == 0,
                           "partial identity query failed");
            Context context;
            {
                Run run(*this, op);
                run.file_fd = file.descriptor;
                run.storage = &storage;
                run.prepare_pipeline(spec, context.value);
                run.execute_pipeline(context.value);
                if (auto* coverage =
                        gst_bin_get_by_name(GST_BIN(run.pipeline), "record_audio_coverage"))
                {
                    guint64 inserted = 0, removed = 0;
                    g_object_get(coverage, "add", &inserted, "drop", &removed, nullptr);
                    gst_object_unref(coverage);
                    std::lock_guard<std::mutex> lock(mutex);
                    state.audio_inserted_samples = inserted;
                    state.audio_removed_samples = removed;
                }
                result = run.result;
                detail = run.detail;
            } // NULL and release the complete graph, including branch/pad references, before fsync.
            if (result == EventKind::Completed)
            {
                if (storage.snapshot().failure != RecordingStorageFailure::None)
                {
                    throw RecordingStorageError(storage.snapshot().failure);
                }
                ensure(fstat(file.descriptor, &st) == 0 && st.st_size > 0,
                       "empty artifact after EOS");
                if (std::uint64_t(st.st_size) > options.storage.file_bytes)
                {
                    throw RecordingStorageError(RecordingStorageFailure::FileLimit);
                }
                ensure_storage(fsync(file.descriptor) == 0, "artifact fsync failed");
                if (options.fault == RecordingFault::BeforeCommit)
                {
                    throw std::runtime_error("injected failure before artifact commit");
                }
                int expected = Open;
                if (!gate.compare_exchange_strong(expected, Publishing))
                {
                    result = EventKind::Stopped;
                    detail = "cancelled before publication decision";
                }
                else
                {
                    // Cancellation after this atomic decision is too late to undo publication.
                    ensure_storage(linkat(directory.descriptor,
                                          partial.c_str(),
                                          directory.descriptor,
                                          filename.c_str(),
                                          0)
                                       == 0,
                                   "no-overwrite artifact publication failed");
                    ensure_storage(fsync(directory.descriptor) == 0,
                                   "artifact publication durability uncertain");
                    committed = true;
                    gate = Published;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        state.artifact = filename;
                    }
                    detail = "MP4 READY after EOS, NULL and durable no-overwrite publication";
                    if (unlinkat(directory.descriptor, partial.c_str(), 0) != 0
                        || fsync(directory.descriptor) != 0)
                    {
                        detail += "; partial cleanup needs reconciliation";
                    }
                }
            }
        }
        catch (const std::exception& e)
        {
            result = EventKind::Failed;
            detail = e.what();
            if (const auto* policy = dynamic_cast<const RecordingStorageError*>(&e))
            {
                failure(recording_storage_reason(policy->reason()));
            }
            else if (const auto* storage = dynamic_cast<const std::system_error*>(&e))
            {
                failure(storage->code().value() == ENOSPC ? "storage_full" : "storage_io");
            }
        }
        if (partial_owned && !committed)
        {
            if (gate == Publishing || gate == Published)
            {
                cleanup_state("reconcile");
            }
            else if (options.retain_failed_partials)
            {
                cleanup_state("retained");
            }
            else
            {
                discard_partial(partial, partial_identity);
            }
        }
        {
            const auto observed = storage.snapshot();
            std::lock_guard<std::mutex> lock(mutex);
            state.storage_limit_bytes = options.storage.file_bytes;
            state.storage_budget_bytes = options.storage.directory_bytes;
            state.storage_reserve_bytes = options.storage.reserve_bytes;
            state.storage_used_before = observed.used_before;
            state.storage_available_before = observed.available_before;
            state.storage_checked_writes = observed.checked_writes;
            state.storage_allowed_end_bytes = observed.allowed_end_bytes;
        }
        preview_request = -1;
        {
            std::lock_guard<std::mutex> lock(mutex);
            state.preview_attached = false;
        }
        std::string final_phase = "Failed";
        if (committed)
        {
            final_phase = "Ready";
        }
        else if (result == EventKind::Stopped)
        {
            final_phase = "Cancelled";
        }
        phase(final_phase, detail);
        emit(op, result, detail, committed, committed ? filename : "");
        finished = true;
    }
};

GstRecorder::GstRecorder(const std::string& path, RecorderOptions options)
    : impl_(new Impl(path, options))
{
    validate_capture_settings(options.capture);
    if (options.segment_ms
        && (options.segment_ms < 1000 || options.segment_ms > 3600000
            || !options.segment_maintenance))
    {
        throw std::invalid_argument("Segment duration must be 1..3600s with maintenance owner");
    }
#if !RKROBOT_ENABLE_K7_CAPTURE
    ensure(options.capture.input != RecordingInput::K7Imx415, "K7 capture disabled in this build");
#endif
    ensure(options.capture.input != RecordingInput::K7Imx415
               || options.fault == RecordingFault::None,
           "fault injection is host-only");
    GError* error = nullptr;
    if (!gst_init_check(nullptr, nullptr, &error))
    {
        const std::string message = error ? error->message : "GStreamer init failed";
        if (error)
        {
            g_error_free(error);
        }
        throw std::runtime_error(message);
    }
    ensure_mpp_color_backend();
    if (options.capture.speech_denoise)
    {
        register_speech_filter();
    }
}

GstRecorder::~GstRecorder()
{
    int expected = Impl::Open;
    impl_->gate.compare_exchange_strong(expected, Impl::Cancelled);
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
}

bool GstRecorder::supports_spec(const Spec& spec) const
{
    return accepts_recording_spec(impl_->options.capture.input, spec);
}

const char* GstRecorder::backend_name() const
{
    return recording_backend_name(impl_->options.capture);
}

bool GstRecorder::start(const Operation& op, const Spec& spec)
{
    impl_->check();
    if (!supports_spec(spec) || !impl_->finished || !spec.video_buffers || spec.video_buffers > 1800
        || !spec.audio_buffers || spec.audio_buffers > 3000 || op.epoch.empty()
        || op.epoch.size() > 64
        || op.epoch.find_first_not_of(
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")
               != std::string::npos)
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
    impl_->video.reset();
    impl_->audio.reset();
    impl_->raw_audio.reset();
    impl_->encoded_video.reset();
    impl_->encoded_audio.reset();
    impl_->preview_track.reset();
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->speech =
            impl_->options.capture.speech_vad ? std::make_shared<SpeechCapture>() : nullptr;
        impl_->state = {};
        impl_->state.operation = op;
        impl_->state.phase = "Preparing";
    }
    impl_->preview_request = -1;
    impl_->stop_requested = false;
    impl_->gate = Impl::Open;
    impl_->finished = false;
    try
    {
        impl_->worker = std::thread(
            [this, op, spec]
            {
                threads::apply(threads::Role::Storage);
                impl_->run(op, spec);
            });
    }
    catch (...)
    {
        impl_->finished = true;
        return false;
    }
    return true;
}

void GstRecorder::cancel(const Operation& op)
{
    impl_->check();
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!(impl_->state.operation == op))
        {
            return;
        }
    }
    int expected = Impl::Open;
    impl_->gate.compare_exchange_strong(expected, Impl::Cancelled);
}

bool GstRecorder::stop(const Operation& op)
{
    impl_->check();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!(impl_->state.operation == op) || impl_->finished || impl_->gate != Impl::Open
        || (impl_->state.phase != "Preparing" && impl_->state.phase != "Recording"
            && impl_->state.phase != "Finalizing"))
    {
        return false;
    }
    impl_->stop_requested = true;
    return true;
}

bool GstRecorder::preview(const Operation& op, bool enabled)
{
    impl_->check();
    if (impl_->finished || impl_->gate != Impl::Open)
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!(impl_->state.operation == op) || impl_->state.phase != "Recording")
        {
            return false;
        }
    }
    int expected = -1;
    return impl_->preview_request.compare_exchange_strong(expected, enabled ? 1 : 0);
}

std::vector<Event> GstRecorder::poll()
{
    impl_->check();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->finished && !impl_->events.empty()
        && (impl_->events.back().kind == EventKind::Completed
            || impl_->events.back().kind == EventKind::Failed
            || impl_->events.back().kind == EventKind::Stopped))
    {
        return {};
    }
    std::vector<Event> result(impl_->events.begin(), impl_->events.end());
    impl_->events.clear();
    return result;
}

RecordingSnapshot GstRecorder::snapshot() const
{
    impl_->check();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto s = impl_->state;
    s.speech = impl_->speech ? impl_->speech->snapshot() : SpeechSnapshot{};
    s.video_buffers = impl_->video.count;
    s.audio_buffers = impl_->audio.count;
    s.encoded_video_buffers = impl_->encoded_video.count;
    s.encoded_audio_buffers = impl_->encoded_audio.count;
    s.preview_buffers = impl_->preview_track.count;
    s.preview_pending = impl_->preview_request != -1;
    s.timestamp_errors = impl_->encoded_video.bad_pts + impl_->encoded_audio.bad_pts;
    s.pcm_input_buffers = impl_->raw_audio.count;
    s.pcm_gap_events = impl_->raw_audio.gaps;
    s.pcm_missing_samples = impl_->raw_audio.missing_samples;
    s.pcm_invalid_timestamps = impl_->raw_audio.bad_pts;
    s.commit_decided = impl_->gate >= Impl::Publishing;
    return s;
}
} // namespace rkrobot
