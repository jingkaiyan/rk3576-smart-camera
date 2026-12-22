#include "media_simulation.hpp"
#include <gst/gst.h>
#include <atomic>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace rkrobot
{
struct GstSimulation::Impl
{
    struct Track
    {
        std::atomic<std::uint64_t> buffers{0}, pts_errors{0};
        std::atomic<bool> caps{false}, segment{false};
        GstClockTime last{GST_CLOCK_TIME_NONE}; // Single source streaming thread.

        void reset()
        {
            buffers = 0;
            pts_errors = 0;
            caps = false;
            segment = false;
            last = GST_CLOCK_TIME_NONE;
        }
    } video, audio;

    SimulationFault fault;
    std::thread::id owner{std::this_thread::get_id()};
    std::thread worker;
    std::atomic<bool> cancelled{false}, finished{true};
    Operation operation;
    mutable std::mutex mutex;
    std::deque<Event> events; // At most one Started and one terminal event per operation.

    explicit Impl(SimulationFault f)
        : fault(f)
    {
    }

    void check() const
    {
        if (owner != std::this_thread::get_id())
        {
            throw std::logic_error("wrong media control thread");
        }
    }

    void emit(const Operation& op, EventKind kind, const std::string& detail = {})
    {
        std::lock_guard<std::mutex> lock(mutex);
        // A single worker emits each kind once, and start refuses undrained events.
        if (events.size() >= 2)
        {
            std::terminate();
        }
        events.push_back({op, kind, detail.substr(0, 512)});
    }

    static GstPadProbeReturn probe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        auto& track = *static_cast<Track*>(data);
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)
        {
            GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
            if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS)
            {
                track.caps = true;
            }
            if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT)
            {
                track.segment = true;
            }
        }
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        {
            GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
            const auto pts = GST_BUFFER_PTS(buffer);
            if (!GST_CLOCK_TIME_IS_VALID(pts)
                || (GST_CLOCK_TIME_IS_VALID(track.last) && pts < track.last))
            {
                ++track.pts_errors;
            }
            track.last = pts;
            ++track.buffers;
        }
        return GST_PAD_PROBE_OK;
    }

    struct Run
    {
        Impl* self;
        Operation op;
        GMainLoop* loop;
        GstBus* bus;
        bool started{false};
        EventKind result{EventKind::Failed};
        std::string detail{"unexpected loop exit"};
        Clock::time_point deadline{Clock::now() + std::chrono::seconds(65)};
    };

    static gboolean dispatch(gpointer data)
    {
        auto& r = *static_cast<Run*>(data);
        if (r.self->cancelled.load())
        {
            r.result = EventKind::Stopped;
            r.detail = "cancelled; pipeline released";
            g_main_loop_quit(r.loop);
            return G_SOURCE_CONTINUE;
        }
        if (!r.started && r.self->video.buffers > 0 && r.self->audio.buffers > 0
            && r.self->video.caps && r.self->audio.caps && r.self->video.segment
            && r.self->audio.segment)
        {
            r.started = true;
            r.self->emit(r.op, EventKind::Started, "both raw streams reached sinks");
        }
        // Bounded work on the dedicated Gst context; streaming callbacks never control tasks.
        for (unsigned n = 0; n < 128; ++n)
        {
            GstMessage* message = gst_bus_pop(r.bus);
            if (!message)
            {
                break;
            }
            const auto type = GST_MESSAGE_TYPE(message);
            if (type == GST_MESSAGE_ERROR)
            {
                GError* error = nullptr;
                gchar* debug = nullptr;
                gst_message_parse_error(message, &error, &debug);
                r.detail = error ? error->message : "GStreamer bus error";
                if (error)
                {
                    g_error_free(error);
                }
                g_free(debug);
                r.result = EventKind::Failed;
                g_main_loop_quit(r.loop);
            }
            else if (type == GST_MESSAGE_EOS)
            {
                r.result = r.started ? EventKind::Completed : EventKind::Failed;
                r.detail = r.started ? "both sinks EOS; pipeline released"
                                     : "EOS before both streams progressed";
                g_main_loop_quit(r.loop);
            }
            gst_message_unref(message);
            if (type == GST_MESSAGE_ERROR || type == GST_MESSAGE_EOS)
            {
                break;
            }
        }
        if (Clock::now() >= r.deadline)
        {
            r.result = EventKind::Failed;
            r.detail = "simulation watchdog";
            g_main_loop_quit(r.loop);
        }
        return G_SOURCE_CONTINUE;
    }

    void run(Operation op, Spec spec)
    {
        auto* context = g_main_context_new();
        g_main_context_push_thread_default(context);
        auto* loop = g_main_loop_new(context, FALSE);
        const std::string video_caps =
            fault == SimulationFault::BadCaps
                ? "video/x-raw,format=INVALID"
                : "video/x-raw,format=NV12,width=320,height=240,framerate=30/1";
        const std::string injection =
            fault == SimulationFault::StreamError ? "identity error-after=3 ! " : "";
        const std::string description =
            "videotestsrc is-live=true num-buffers=" + std::to_string(spec.video_buffers) + " ! "
            + video_caps + " ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 ! "
            + injection
            + "fakesink name=vsink sync=true "
              "audiotestsrc is-live=true samplesperbuffer=320 num-buffers="
            + std::to_string(spec.audio_buffers)
            + " ! audio/x-raw,format=S16LE,rate=16000,channels=1 "
              "! queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 ! fakesink name=asink "
              "sync=true";
        GError* error = nullptr;
        GstElement* pipeline = gst_parse_launch(description.c_str(), &error);
        EventKind result = EventKind::Failed;
        std::string detail;
        if (error)
        {
            detail = error->message;
            g_error_free(error);
        }
        else if (!pipeline || !GST_IS_PIPELINE(pipeline))
        {
            detail = "invalid simulation pipeline";
        }
        else
        {
            GstElement* vsink = gst_bin_get_by_name(GST_BIN(pipeline), "vsink");
            GstElement* asink = gst_bin_get_by_name(GST_BIN(pipeline), "asink");
            GstPad* vp = vsink ? gst_element_get_static_pad(vsink, "sink") : nullptr;
            GstPad* ap = asink ? gst_element_get_static_pad(asink, "sink") : nullptr;
            if (!vp || !ap)
            {
                detail = "missing sink pad";
            }
            else
            {
                const auto mask = static_cast<GstPadProbeType>(
                    GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM);
                const auto vprobe = gst_pad_add_probe(vp, mask, probe, &video, nullptr);
                const auto aprobe = gst_pad_add_probe(ap, mask, probe, &audio, nullptr);
                auto* bus = gst_element_get_bus(pipeline);
                Run run{this, op, loop, bus};
                auto* timer = g_timeout_source_new(5);
                g_source_set_callback(timer, dispatch, &run, nullptr);
                g_source_attach(timer, context);
                if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
                {
                    detail = "PLAYING transition failed";
                }
                else
                {
                    g_main_loop_run(loop);
                    result = run.result;
                    detail = run.detail;
                }
                g_source_destroy(timer);
                g_source_unref(timer);
                // Join streaming tasks before releasing Track callback state or emitting terminal.
                gst_element_set_state(pipeline, GST_STATE_NULL);
                gst_pad_remove_probe(vp, vprobe);
                gst_pad_remove_probe(ap, aprobe);
                gst_object_unref(bus);
            }
            if (vp)
            {
                gst_object_unref(vp);
            }
            if (ap)
            {
                gst_object_unref(ap);
            }
            if (vsink)
            {
                gst_object_unref(vsink);
            }
            if (asink)
            {
                gst_object_unref(asink);
            }
        }
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(pipeline);
        }
        g_main_loop_unref(loop);
        g_main_context_pop_thread_default(context);
        g_main_context_unref(context);
        emit(op, result, detail);
        finished.store(true);
    }
};

GstSimulation::GstSimulation(SimulationFault fault)
    : impl_(new Impl(fault))
{
    GError* error = nullptr;
    if (!gst_init_check(nullptr, nullptr, &error))
    {
        const std::string message = error ? error->message : "GStreamer initialization failed";
        if (error)
        {
            g_error_free(error);
        }
        throw std::runtime_error(message);
    }
}

GstSimulation::~GstSimulation()
{
    impl_->cancelled = true;
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
}

bool GstSimulation::start(const Operation& op, const Spec& spec)
{
    impl_->check();
    if (!spec.video_buffers || spec.video_buffers > 1800 || !spec.audio_buffers
        || spec.audio_buffers > 3000 || !impl_->finished.load())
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
    impl_->operation = op;
    impl_->cancelled = false;
    impl_->finished = false;
    try
    {
        impl_->worker = std::thread(
            [this, op, spec]
            {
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

void GstSimulation::cancel(const Operation& op)
{
    impl_->check();
    if (op == impl_->operation)
    {
        impl_->cancelled = true;
    }
}

std::vector<Event> GstSimulation::poll()
{
    impl_->check();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    // Do not hand terminal to application until worker exited its cleanup path.
    if (!impl_->finished.load() && !impl_->events.empty()
        && impl_->events.back().kind != EventKind::Started)
    {
        return {};
    }
    std::vector<Event> out(impl_->events.begin(), impl_->events.end());
    impl_->events.clear();
    return out;
}

MediaStats GstSimulation::stats() const
{
    return {impl_->video.buffers.load(),
            impl_->audio.buffers.load(),
            impl_->video.pts_errors.load(),
            impl_->audio.pts_errors.load(),
            impl_->video.caps.load(),
            impl_->audio.caps.load(),
            impl_->video.segment.load(),
            impl_->audio.segment.load()};
}
} // namespace rkrobot
