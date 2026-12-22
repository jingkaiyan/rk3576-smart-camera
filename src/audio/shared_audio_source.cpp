#include "media_input_gate.hpp"
#include "shared_audio_source.hpp"
#include "gst_encoded_consumer_limit.hpp"
#include "gst_speech_branch.hpp"
#include "gst_speech_filter.hpp"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace rkrobot
{
namespace
{
struct DeliveryCounters
{
    std::atomic<std::uint64_t> submitted_buffers{0}, target_not_ready{0}, before_target_base{0};
    std::atomic<std::uint64_t> invalid_time{0}, queue_overflows{0}, flow_errors{0};
    std::atomic<std::uint64_t> peak_queue_buffers{0}, peak_queue_bytes{0};

    static void peak(std::atomic<std::uint64_t>& maximum, std::uint64_t value)
    {
        auto current = maximum.load(std::memory_order_relaxed);
        while (value > current
               && !maximum.compare_exchange_weak(current, value, std::memory_order_relaxed))
        {
        }
    }

    SharedAudioDeliverySnapshot snapshot() const
    {
        return {submitted_buffers.load(),
                target_not_ready.load(),
                before_target_base.load(),
                invalid_time.load(),
                queue_overflows.load(),
                flow_errors.load(),
                peak_queue_buffers.load(),
                peak_queue_bytes.load()};
    }
};

struct Subscriber
{
    GstElement* source;
    GWeakRef pipeline;
    std::shared_ptr<MediaInputGate> gate;
    bool failed{false};
    std::shared_ptr<DeliveryCounters> counters;
    // 500 ms of mono S16/48k PCM. Bounded independently for every subscriber.
    static constexpr guint64 buffer_limit = 50;
    static constexpr guint64 byte_limit = 48000;

    Subscriber(GstElement* target, GstElement* appsrc, std::shared_ptr<DeliveryCounters> stats)
        : source(appsrc),
          gate(media_input_gate(target)),
          counters(std::move(stats))
    {
        g_weak_ref_init(&pipeline, G_OBJECT(target));
        g_object_set(source,
                     "max-buffers",
                     buffer_limit,
                     "max-bytes",
                     byte_limit,
                     "max-time",
                     guint64(500 * GST_MSECOND),
                     "block",
                     FALSE,
                     "leaky-type",
                     0,
                     nullptr);
    }

    ~Subscriber()
    {
        g_weak_ref_clear(&pipeline);
        gst_object_unref(source);
    }

    void push(GstBuffer* input, GstClockTime input_base)
    {
        std::lock_guard<std::mutex> admission(gate->mutex);
        if (gate->sealed || gate->awaiting_video_keyframe)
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
            ++counters->target_not_ready;
            return;
        }
        const auto base = gst_element_get_base_time(target);
        gst_object_unref(target);
        const auto pts = GST_BUFFER_PTS(input);
        if (!base || !GST_CLOCK_TIME_IS_VALID(base))
        {
            ++counters->target_not_ready;
            return;
        }
        if (!GST_CLOCK_TIME_IS_VALID(pts) || pts > GST_CLOCK_TIME_NONE - input_base)
        {
            ++counters->invalid_time;
            return;
        }
        if (pts + input_base < base)
        {
            ++counters->before_target_base;
            return;
        }
        guint64 queued_buffers = 0, queued_bytes = 0;
        g_object_get(source,
                     "current-level-buffers",
                     &queued_buffers,
                     "current-level-bytes",
                     &queued_bytes,
                     nullptr);
        DeliveryCounters::peak(counters->peak_queue_buffers, queued_buffers);
        DeliveryCounters::peak(counters->peak_queue_bytes, queued_bytes);
        const auto size = gst_buffer_get_size(input);
        // One producer owns this subscription; the consumer can only reduce these levels.
        // Never block the shared capture or silently leak PCM when a consumer stalls.
        if (queued_buffers >= buffer_limit || size > byte_limit || queued_bytes > byte_limit - size)
        {
            failed = true;
            ++counters->queue_overflows;
            auto* error = g_error_new_literal(GST_RESOURCE_ERROR,
                                              GST_RESOURCE_ERROR_NO_SPACE_LEFT,
                                              "Shared PCM consumer queue limit reached");
            gst_element_post_message(
                source,
                gst_message_new_error_with_details(
                    GST_OBJECT(source), error, nullptr, pcm_consumer_limit_details()));
            g_error_free(error);
            return;
        }
        auto* buffer = gst_buffer_copy(input);
        GST_BUFFER_PTS(buffer) = pts + input_base - base;
        GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_NONE;
        GstFlowReturn flow = GST_FLOW_OK;
        g_signal_emit_by_name(source, "push-buffer", buffer, &flow);
        gst_buffer_unref(buffer);
        if (flow == GST_FLOW_OK)
        {
            ++counters->submitted_buffers;
        }
        else if (flow != GST_FLOW_EOS && flow != GST_FLOW_FLUSHING)
        {
            failed = true;
            ++counters->flow_errors;
            auto* error = g_error_new_literal(GST_RESOURCE_ERROR,
                                              GST_RESOURCE_ERROR_WRITE,
                                              "Shared PCM consumer rejected a buffer");
            gst_element_post_message(source,
                                     gst_message_new_error(GST_OBJECT(source), error, nullptr));
            g_error_free(error);
        }
        // EOS/flushing belongs to this subscriber, never to the shared input.
    }
};

void release_subscription(gpointer value)
{
    delete static_cast<std::shared_ptr<Subscriber>*>(value);
}

void system_clock(GstElement* pipeline)
{
    auto* clock = gst_system_clock_obtain();
    gst_pipeline_use_clock(GST_PIPELINE(pipeline), clock);
    gst_object_unref(clock);
}
} // namespace

struct SharedAudioSource::Impl
{
    GstElement* pipeline{nullptr};
    GstBus* bus{nullptr};
    bool microphone{false};
    std::string failure;
    std::shared_ptr<SpeechCapture> capture = std::make_shared<SpeechCapture>();
    std::mutex mutex;
    std::vector<std::weak_ptr<Subscriber>> subscribers;
    std::shared_ptr<DeliveryCounters> counters = std::make_shared<DeliveryCounters>();

    ~Impl()
    {
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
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

    static void handoff(GstElement*, GstBuffer* buffer, GstPad*, gpointer data) noexcept
    {
        auto& self = *static_cast<Impl*>(data);
        try
        {
            std::vector<std::shared_ptr<Subscriber>> targets;
            {
                std::lock_guard<std::mutex> lock(self.mutex);
                self.subscribers.erase(std::remove_if(self.subscribers.begin(),
                                                      self.subscribers.end(),
                                                      [](const auto& item)
                                                      {
                                                          return item.expired();
                                                      }),
                                       self.subscribers.end());
                for (const auto& item : self.subscribers)
                {
                    if (auto value = item.lock())
                    {
                        targets.push_back(std::move(value));
                    }
                }
            }
            const auto base = gst_element_get_base_time(self.pipeline);
            for (const auto& target : targets)
            {
                target->push(buffer, base);
            }
        }
        catch (...)
        {
            self.capture->error();
        }
    }
};

SharedAudioSource::SharedAudioSource(bool microphone, bool denoise)
    : impl_(std::make_unique<Impl>())
{
    impl_->microphone = microphone;
    gst_init(nullptr, nullptr);
    if (denoise)
    {
        register_speech_filter();
    }
    std::string graph = microphone
                            ? "alsasrc name=microphone ! "
                              "audio/x-raw,format=S16LE,rate=48000,channels=2 ! audioconvert ! "
                            : "audiotestsrc is-live=true wave=silence samplesperbuffer=480 ! ";
    graph += "audio/x-raw,format=S16LE,rate=48000,channels=1 ! ";
    if (denoise)
    {
        graph += "rkspeechdenoise name=denoise ! ";
    }
    graph += "tee name=pcm ! queue max-size-buffers=8 max-size-bytes=0 max-size-time=0 "
             "leaky=downstream ! "
             "fakesink name=speech_sink signal-handoffs=true sync=false async=false "
             "pcm. ! queue name=pcm-broadcast-queue max-size-buffers=8 max-size-bytes=0 "
             "max-size-time=0 leaky=downstream ! "
             "fakesink name=broadcast signal-handoffs=true sync=false async=false";
    GError* error = nullptr;
    impl_->pipeline = gst_parse_launch(graph.c_str(), &error);
    if (error)
    {
        const std::string message = error->message;
        g_error_free(error);
        throw std::runtime_error(message);
    }
    if (!impl_->pipeline)
    {
        throw std::runtime_error("shared audio graph failed");
    }
    if (microphone)
    {
        auto* source = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "microphone");
        g_object_set(source, "device", "hw:CARD=rockchipes8388,DEV=0", nullptr);
        gst_object_unref(source);
    }
    system_clock(impl_->pipeline);
    attach_speech_branch(impl_->pipeline, impl_->capture);
    auto* sink = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "broadcast");
    g_signal_connect(sink, "handoff", G_CALLBACK(Impl::handoff), impl_.get());
    gst_object_unref(sink);
    if (g_getenv("RKROBOT_TRACE_PCM"))
    {
        auto* queue = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "pcm-broadcast-queue");
        g_signal_connect(queue,
                         "overrun",
                         G_CALLBACK(+[](GstElement*, gpointer)
                                    {
                                        g_printerr("PCM broadcast queue OVERRUN\n");
                                    }),
                         nullptr);
        gst_object_unref(queue);
    }
    impl_->bus = gst_element_get_bus(impl_->pipeline);
    if (gst_element_set_state(impl_->pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE
        || gst_element_get_state(impl_->pipeline, nullptr, nullptr, 3 * GST_SECOND)
               == GST_STATE_CHANGE_FAILURE)
    {
        throw std::runtime_error("shared audio input failed");
    }
    check();
}

SharedAudioSource::~SharedAudioSource() = default;

void SharedAudioSource::attach(GstElement* pipeline)
{
    auto* source = gst_bin_get_by_name(GST_BIN(pipeline), "microphone");
    if (!source)
    {
        throw std::runtime_error("shared audio appsrc missing");
    }
    if (g_object_get_data(G_OBJECT(pipeline), "rk-audio-subscription"))
    {
        gst_object_unref(source);
        throw std::runtime_error("duplicate audio subscription");
    }
    system_clock(pipeline);
    auto subscriber = std::make_shared<Subscriber>(pipeline, source, impl_->counters);
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->subscribers.erase(std::remove_if(impl_->subscribers.begin(),
                                            impl_->subscribers.end(),
                                            [](const auto& item)
                                            {
                                                return item.expired();
                                            }),
                             impl_->subscribers.end());
    if (impl_->subscribers.size() >= 4)
    {
        throw std::runtime_error("audio subscriber limit");
    }
    impl_->subscribers.push_back(subscriber);
    g_object_set_data_full(G_OBJECT(pipeline),
                           "rk-audio-subscription",
                           new std::shared_ptr<Subscriber>(std::move(subscriber)),
                           release_subscription);
}

SharedAudioDeliverySnapshot SharedAudioSource::delivery() const
{
    return impl_->counters->snapshot();
}

SpeechSnapshot SharedAudioSource::speech() const
{
    return impl_->capture->snapshot();
}

bool SharedAudioSource::microphone() const
{
    return impl_->microphone;
}

void SharedAudioSource::check()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->failure.empty())
    {
        throw std::runtime_error(impl_->failure);
    }
    auto* message = gst_bus_pop_filtered(
        impl_->bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    if (message)
    {
        gst_message_unref(message);
        impl_->failure = "shared audio input stopped or failed";
        throw std::runtime_error(impl_->failure);
    }
    if (speech().errors)
    {
        impl_->failure = "shared speech processing failed";
        throw std::runtime_error(impl_->failure);
    }
}
} // namespace rkrobot
