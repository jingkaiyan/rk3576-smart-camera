#include "rkcam_encoder_trace.hpp"
#include "gst_thread_policy.hpp"
#include "media_input_gate.hpp"
#include "gst_encoded_consumer_limit.hpp"
#include "shared_video_encoder.hpp"
#include <cstdlib>
#include "shared_video_source.hpp"
#include "gst_keyframe.hpp"
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/gstvideoencoder.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace rkrobot
{
namespace
{
constexpr guint64 encoded_max_buffers = 16;
constexpr guint64 encoded_max_bytes = 4 * 1024 * 1024;
constexpr gint64 keyframe_retry_us = 200000;

struct EncodedObserver
{
    std::function<void(GstBuffer*, std::uint64_t)> callback;
};

struct Consumer
{
    GWeakRef pipeline;
    GstElement* source;
    std::shared_ptr<MediaInputGate> gate;
    std::atomic<bool> waiting{true}, failed{false};

    explicit Consumer(GstElement* target, GstElement* input)
        : source(input),
          gate(media_input_gate(target))
    {
        g_weak_ref_init(&pipeline, G_OBJECT(target));
        std::lock_guard<std::mutex> admission(gate->mutex);
        gate->awaiting_video_keyframe = true;
    }

    ~Consumer()
    {
        g_weak_ref_clear(&pipeline);
        gst_object_unref(source);
    }

    void push(GstBuffer* input, GstClockTime origin, GstCaps* caps)
    {
        std::lock_guard<std::mutex> admission(gate->mutex);
        if (gate->sealed)
        {
            return;
        }
        if (failed)
        {
            return;
        }
        auto* target = GST_ELEMENT(g_weak_ref_get(&pipeline));
        if (!target)
        {
            return;
        }
        const auto base = gst_element_get_base_time(target);
        if (!base || !GST_CLOCK_TIME_IS_VALID(origin)
            || !GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(input))
            || GST_BUFFER_PTS(input) >= GST_CLOCK_TIME_NONE - origin
            || GST_BUFFER_PTS(input) + origin < base)
        {
            gst_object_unref(target);
            return;
        }
        if (waiting && GST_BUFFER_FLAG_IS_SET(input, GST_BUFFER_FLAG_DELTA_UNIT))
        {
            gst_object_unref(target);
            return;
        }
        guint64 buffers = 0, bytes = 0;
        g_object_get(
            source, "current-level-buffers", &buffers, "current-level-bytes", &bytes, nullptr);
        if (buffers >= encoded_max_buffers || bytes >= encoded_max_bytes
            || gst_buffer_get_size(input) > encoded_max_bytes - bytes)
        {
            failed = true;
            auto* error = g_error_new_literal(GST_RESOURCE_ERROR,
                                              GST_RESOURCE_ERROR_NO_SPACE_LEFT,
                                              "Shared video consumer exceeded its bounded queue");
            gst_element_post_message(
                target,
                gst_message_new_error_with_details(
                    GST_OBJECT(source), error, nullptr, encoded_consumer_limit_details()));
            g_error_free(error);
            gst_object_unref(target);
            return;
        }
        gst_app_src_set_caps(GST_APP_SRC(source), caps);
        auto* buffer = gst_buffer_copy(input);
        if (!buffer)
        {
            gst_object_unref(target);
            throw std::runtime_error("Encoded metadata allocation failed");
        }
        GST_BUFFER_PTS(buffer) = GST_BUFFER_PTS(input) + origin - base;
        if(g_getenv("K7_FRAME_STATS")){
            auto ticks=gst_util_uint64_scale(GST_BUFFER_PTS(buffer),90000,GST_SECOND);
            g_printerr("g4_mux enc_pts=%llu pts90=%llu mux_ns=%llu\n",
                (unsigned long long)GST_BUFFER_PTS(input),
                (unsigned long long)((ticks+324000000)&0x1ffffffffULL),
                (unsigned long long)gst_util_get_timestamp());
        }
        GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_IS_VALID(GST_BUFFER_DTS(input))
                                         && GST_BUFFER_DTS(input) < GST_CLOCK_TIME_NONE - origin
                                         && GST_BUFFER_DTS(input) + origin >= base
                                     ? GST_BUFFER_DTS(input) + origin - base
                                     : GST_CLOCK_TIME_NONE;
        waiting = false;
        gate->awaiting_video_keyframe = false;
        const auto flow = gst_app_src_push_buffer(GST_APP_SRC(source), buffer);
        if (flow != GST_FLOW_OK && flow != GST_FLOW_FLUSHING && flow != GST_FLOW_EOS)
        {
            failed = true;
        }
        gst_object_unref(target);
    }
};
} // namespace

struct SharedVideoEncoder::Impl
{
    std::shared_ptr<SharedVideoSource> input;
    GstElement* pipeline{};
    GstElement* encoder{};
    unsigned bitrate{}, gop{}, request_sequence{};
    gint64 next_keyframe{};
    std::mutex mutex;
    std::vector<std::weak_ptr<Consumer>> consumers;
    std::vector<std::weak_ptr<EncodedObserver>> observers;
    std::atomic<bool> callback_failed{false};
    std::string failure;

    struct StageProgress
    {
        std::atomic<std::uint64_t> frames{}, timed_frames{}, age_us{};

        void observe(GstElement* pipeline, GstBuffer* buffer)
        {
            const auto pts = GST_BUFFER_PTS(buffer);
            const auto base = gst_element_get_base_time(pipeline);
            const auto now = gst_util_get_timestamp();
            if (GST_CLOCK_TIME_IS_VALID(pts) && base && now >= base && now - base >= pts)
            {
                age_us.fetch_add((now - base - pts) / GST_USECOND, std::memory_order_relaxed);
                timed_frames.fetch_add(1, std::memory_order_relaxed);
            }
            frames.fetch_add(1, std::memory_order_relaxed);
        }

        SharedEncoderProgress::Stage snapshot() const
        {
            return {frames.load(std::memory_order_relaxed),
                    timed_frames.load(std::memory_order_relaxed),
                    age_us.load(std::memory_order_relaxed)};
        }
    };

    std::atomic<bool> enabled{true};
    StageProgress input_progress, output_progress;
    rkcam::EncoderTrace tracker;
    const bool audit = g_getenv("RKROBOT_4K_BUFFER_AUDIT") != nullptr;

    void audit_buffer(const char* stage, GstBuffer* buffer)
    {
        if (!audit || !GST_BUFFER_PTS_IS_VALID(buffer))
            return;
        const auto input = gst_element_get_base_time(pipeline) + GST_BUFFER_PTS(buffer);
        g_printerr("pool_audit stage=%s input_us=%llu at_us=%llu\n", stage,
                   static_cast<unsigned long long>(input / GST_USECOND),
                   static_cast<unsigned long long>(gst_util_get_timestamp() / GST_USECOND));
    }

    static GstPadProbeReturn observe_input(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        auto& self = *static_cast<Impl*>(data);
        if (!self.enabled.load(std::memory_order_relaxed)) return GST_PAD_PROBE_DROP;
        self.tracker.trace(GST_PAD_PROBE_INFO_BUFFER(info),false);
        self.input_progress.observe(self.pipeline, GST_PAD_PROBE_INFO_BUFFER(info));
        self.audit_buffer("mpp-input-pad", GST_PAD_PROBE_INFO_BUFFER(info));
        return GST_PAD_PROBE_OK;
    }

    ~Impl()
    {
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
        }
        if (encoder)
        {
            gst_object_unref(encoder);
        }
        if (pipeline)
        {
            gst_object_unref(pipeline);
        }
    }

    static void deliver(GstElement*, GstBuffer* buffer, GstPad* pad, gpointer data) noexcept
    {
        auto& self = *static_cast<Impl*>(data);
        self.tracker.trace(buffer,true);
        self.output_progress.observe(self.pipeline, buffer);
        self.audit_buffer("mpp-output", buffer);
        try
        {
            std::vector<std::shared_ptr<Consumer>> targets;
            std::vector<std::shared_ptr<EncodedObserver>> listeners;
            {
                std::lock_guard<std::mutex> lock(self.mutex);
                self.consumers.erase(std::remove_if(self.consumers.begin(),
                                                    self.consumers.end(),
                                                    [](const auto& value)
                                                    {
                                                        return value.expired();
                                                    }),
                                     self.consumers.end());
                self.observers.erase(std::remove_if(self.observers.begin(),
                                                    self.observers.end(),
                                                    [](const auto& value)
                                                    {
                                                        return value.expired();
                                                    }),
                                     self.observers.end());
                for (const auto& item : self.observers)
                {
                    if (auto listener = item.lock())
                    {
                        listeners.push_back(listener);
                    }
                }
                for (const auto& item : self.consumers)
                {
                    if (auto consumer = item.lock())
                    {
                        targets.push_back(consumer);
                    }
                }
            }
            std::unique_ptr<GstCaps, void (*)(GstCaps*)> caps(gst_pad_get_current_caps(pad),
                                                              [](GstCaps* value)
                                                              {
                                                                  if (value)
                                                                  {
                                                                      gst_caps_unref(value);
                                                                  }
                                                              });
            if (!caps)
            {
                return;
            }
            const auto base = gst_element_get_base_time(self.pipeline);
            for (const auto& target : targets)
            {
                target->push(buffer, base, caps.get());
            }
            for (const auto& listener : listeners)
            {
                listener->callback(buffer, base);
            }
        }
        catch (...)
        {
            self.callback_failed = true;
        }
    }
};

SharedVideoEncoder::SharedVideoEncoder(std::shared_ptr<SharedVideoSource> input,
                                       unsigned bitrate,
                                       unsigned gop, Codec codec)
    : codec_(codec), impl_(std::make_unique<Impl>())
{
    if (!input || !input->camera() || bitrate < 100000 || bitrate > input->encoder_bitrate_limit()
        || !gop || gop > 300)
    {
        throw std::invalid_argument("Invalid shared video encoder configuration");
    }
    impl_->input = std::move(input);
    impl_->bitrate = bitrate;
    impl_->gop = gop;
    // appsrc and MPP already provide independent streaming/input workers.
    // An additional raw queue competes with scanout for the same capture leases.
    // CAPS arrives asynchronously. Select the MPP depth from the fixed camera profile.
    const unsigned max_pending = impl_->input->configured_width() >= 3840 ? 4 : 2;
    std::string graph = "appsrc name=camera is-live=true format=time block=false ! ";
    graph += "mpph265enc name=shared_encoder max-reenc=0 ";
    graph += "bps=" + std::to_string(bitrate) + " gop=" + std::to_string(gop)
             + " max-pending=" + std::to_string(max_pending) + " allow-unaligned-vstride=true ! ";
    graph += "h265parse config-interval=-1 ! video/x-h265,";
    graph += "stream-format=byte-stream,alignment=au ! fakesink name=encoded "
             "signal-handoffs=true sync=false async=false enable-last-sample=false";
    GError* error = nullptr;
    impl_->pipeline = gst_parse_launch(graph.c_str(), &error);
    if (!impl_->pipeline || error)
    {
        const std::string message = error ? error->message : "Shared video graph unavailable";
        g_clear_error(&error);
        throw std::runtime_error(message);
    }
    impl_->encoder = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "shared_encoder");
    auto* input_pad = gst_element_get_static_pad(impl_->encoder, "sink");
    gst_pad_add_probe(
        input_pad, GST_PAD_PROBE_TYPE_BUFFER, Impl::observe_input, impl_.get(), nullptr);
    gst_object_unref(input_pad);
    auto* sink = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "encoded");
    g_signal_connect(sink, "handoff", G_CALLBACK(Impl::deliver), impl_.get());
    gst_object_unref(sink);
    impl_->input->attach(impl_->pipeline);
    // Reserve one extra pending raw frame for UHD60 bursts. Keep the leaky
    // policy and stay inside the DMA consumer's eight-frame credit window.
    if (impl_->input->configured_width()==3840 && impl_->input->encoder_bitrate_limit()==24000000)
    {
        auto* camera = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "camera");
        g_object_set(camera, "max-buffers", guint64{3}, nullptr);
        gst_object_unref(camera);
    }
    threads::bind_tasks(impl_->pipeline, threads::Role::Codec);
    if (gst_element_set_state(impl_->pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    {
        throw std::runtime_error("Shared video encoder failed to start");
    }
}

SharedVideoEncoder::Codec SharedVideoEncoder::configured_codec()
{
    return Codec::Hevc;
}

SharedVideoEncoder::~SharedVideoEncoder() = default;

SharedEncoderProgress SharedVideoEncoder::progress() const
{
    return {impl_->input_progress.snapshot(), impl_->output_progress.snapshot()};
}

void SharedVideoEncoder::attach(GstElement* pipeline)
{
    if (!pipeline || !GST_IS_PIPELINE(pipeline))
    {
        throw std::invalid_argument("Shared video target must be a pipeline");
    }
    auto* source = gst_bin_get_by_name(GST_BIN(pipeline), "encoded_camera");
    if (!source || !GST_IS_APP_SRC(source))
    {
        if (source)
        {
            gst_object_unref(source);
        }
        throw std::invalid_argument("Shared video target requires encoded_camera appsrc");
    }
    if (g_object_get_data(G_OBJECT(pipeline), "rk-shared-video"))
    {
        gst_object_unref(source);
        throw std::invalid_argument("Duplicate video subscription");
    }
    auto* clock = gst_system_clock_obtain();
    gst_pipeline_use_clock(GST_PIPELINE(pipeline), clock);
    gst_object_unref(clock);
    g_object_set(source,
                 "is-live",
                 TRUE,
                 "format",
                 GST_FORMAT_TIME,
                 "block",
                 FALSE,
                 "max-buffers",
                 encoded_max_buffers,
                 "max-bytes",
                 encoded_max_bytes,
                 nullptr);
    auto consumer = std::make_shared<Consumer>(pipeline, source);
    g_object_set_data_full(G_OBJECT(pipeline),
                           "rk-shared-video",
                           new std::shared_ptr<Consumer>(consumer),
                           [](gpointer data)
                           {
                               delete static_cast<std::shared_ptr<Consumer>*>(data);
                           });
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->consumers.push_back(consumer);
}

std::shared_ptr<void>
SharedVideoEncoder::observe(std::function<void(GstBuffer*, std::uint64_t)> callback)
{
    if (!callback)
    {
        throw std::invalid_argument("Empty video observer");
    }
    auto observer = std::make_shared<EncodedObserver>();
    observer->callback = std::move(callback);
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->observers.push_back(observer);
    return observer;
}

void SharedVideoEncoder::set_demand(bool enabled)
{
    if (!impl_->enabled.exchange(enabled) && enabled)
        request_video_keyframe(impl_->encoder, ++impl_->request_sequence);
}

void SharedVideoEncoder::check(bool live_reader_waiting)
{
    if (!impl_->failure.empty())
    {
        throw std::runtime_error(impl_->failure);
    }
    if (impl_->callback_failed)
    {
        impl_->failure = "Shared video dispatch failed";
    }
    try
    {
        impl_->input->check();
    }
    catch (const std::exception& error)
    {
        impl_->failure = error.what();
        throw;
    }
    auto* bus = gst_element_get_bus(impl_->pipeline);
    auto* message =
        gst_bus_pop_filtered(bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    gst_object_unref(bus);
    if (message)
    {
        GError* error = nullptr;
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
        {
            gst_message_parse_error(message, &error, nullptr);
        }
        impl_->failure = error ? error->message : "Shared video encoder ended unexpectedly";
        g_clear_error(&error);
        gst_message_unref(message);
    }
    if (!impl_->failure.empty())
    {
        throw std::runtime_error(impl_->failure);
    }
    bool waiting = live_reader_waiting;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        for (const auto& item : impl_->consumers)
        {
            if (auto value = item.lock())
            {
                waiting |= value->waiting && !value->failed;
            }
        }
    }
    const auto now = g_get_monotonic_time();
    if (waiting && now >= impl_->next_keyframe)
    {
        request_video_keyframe(impl_->encoder, ++impl_->request_sequence);
        impl_->next_keyframe = now + keyframe_retry_us;
    }
}

unsigned SharedVideoEncoder::bitrate() const
{
    return impl_->bitrate;
}

void SharedVideoEncoder::set_bitrate(unsigned bitrate, GstElement* idle_loopback)
{
    if (bitrate < 100000 || bitrate > impl_->input->encoder_bitrate_limit())
    {
        throw std::invalid_argument("Publishing bitrate outside supported range");
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        unsigned active = 0;
        for (const auto& consumer : impl_->consumers)
        {
            // The permanent RTP feed has no viewer when its peer lease expires.
            const auto target = consumer.lock();
            const auto* ignored = idle_loopback
                ? static_cast<std::shared_ptr<Consumer>*>(g_object_get_data(
                      G_OBJECT(idle_loopback), "rk-shared-video")) : nullptr;
            if (target && (!ignored || *ignored != target)) ++active;
        }
        if (active > 1)
        {
            throw std::logic_error("Adaptive bitrate requires an exclusive publishing encoder");
        }
    }
    // MPP applies prop_dirty in handle_frame under the video encoder stream lock.
    GST_VIDEO_ENCODER_STREAM_LOCK(impl_->encoder);
    g_object_set(impl_->encoder, "bps", bitrate, nullptr);
    GST_VIDEO_ENCODER_STREAM_UNLOCK(impl_->encoder);
    impl_->bitrate = bitrate;
    request_video_keyframe(impl_->encoder, ++impl_->request_sequence);
}

unsigned SharedVideoEncoder::gop() const
{
    return impl_->gop;
}

bool SharedVideoEncoder::owns(const std::shared_ptr<SharedVideoSource>& source) const
{
    return impl_->input == source;
}
} // namespace rkrobot
