#include "shared_audio_source.hpp"
#include "gst_encoded_consumer_limit.hpp"
#include <gst/gst.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
using namespace std::chrono_literals;

void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

template <class Predicate> void wait_for(Predicate ready, std::chrono::milliseconds budget)
{
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (!ready())
    {
        require(std::chrono::steady_clock::now() < deadline, "PCM test deadline exceeded");
        std::this_thread::sleep_for(5ms);
    }
}

class Consumer
{
  public:
    std::atomic<unsigned> buffers{0}, gaps{0};

    Consumer(rkrobot::SharedAudioSource& owner, bool transient_stall, bool permanently_slow)
        : transient_stall_(transient_stall)
    {
        const char* graph =
            permanently_slow
                ? "appsrc name=microphone is-live=true format=time "
                  "caps=audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! "
                  "identity sleep-time=30000 ! fakesink sync=false async=false "
                  "signal-handoffs=true name=output"
                : "appsrc name=microphone is-live=true format=time "
                  "caps=audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! "
                  "fakesink sync=false async=false signal-handoffs=true name=output";
        GError* error = nullptr;
        pipeline_ = gst_parse_launch(graph, &error);
        if (error)
        {
            g_clear_error(&error);
            throw std::runtime_error("PCM consumer graph failed");
        }
        require(pipeline_ != nullptr, "PCM consumer pipeline missing");
        owner.attach(pipeline_);
        auto* source = gst_bin_get_by_name(GST_BIN(pipeline_), "microphone");
        guint64 max_buffers = 0, max_bytes = 0;
        gboolean block = TRUE;
        int leaky = -1;
        g_object_get(source,
                     "max-buffers",
                     &max_buffers,
                     "max-bytes",
                     &max_bytes,
                     "block",
                     &block,
                     "leaky-type",
                     &leaky,
                     nullptr);
        gst_object_unref(source);
        require(max_buffers == 50 && max_bytes == 48000 && !block && leaky == 0,
                "Shared PCM queue policy differs from its bounded nonblocking contract");
        auto* sink = gst_bin_get_by_name(GST_BIN(pipeline_), "output");
        g_signal_connect(sink, "handoff", G_CALLBACK(receive), this);
        gst_object_unref(sink);
        require(gst_element_set_state(pipeline_, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "PCM consumer did not start");
    }

    ~Consumer()
    {
        if (pipeline_)
        {
            gst_element_set_state(pipeline_, GST_STATE_NULL);
            gst_object_unref(pipeline_);
        }
    }

    GstMessage* error()
    {
        auto* bus = gst_element_get_bus(pipeline_);
        auto* result = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        gst_object_unref(bus);
        return result;
    }

  private:
    GstElement* pipeline_{};
    bool transient_stall_;
    GstClockTime expected_{GST_CLOCK_TIME_NONE};

    static void receive(GstElement*, GstBuffer* buffer, GstPad*, gpointer value)
    {
        auto& self = *static_cast<Consumer*>(value);
        const auto pts = GST_BUFFER_PTS(buffer), duration = GST_BUFFER_DURATION(buffer);
        if (!GST_CLOCK_TIME_IS_VALID(pts) || !GST_CLOCK_TIME_IS_VALID(duration)
            || (GST_CLOCK_TIME_IS_VALID(self.expected_) && pts != self.expected_))
        {
            ++self.gaps;
        }
        self.expected_ = pts + duration;
        const auto count = ++self.buffers;
        if (self.transient_stall_ && (count == 1 || count == 70))
        {
            std::this_thread::sleep_for(250ms);
        }
    }
};

void transient_backpressure()
{
    rkrobot::SharedAudioSource source(false, false);
    Consumer stalled(source, true, false), healthy(source, false, false);
    wait_for(
        [&]
        {
            return stalled.buffers >= 130 && healthy.buffers >= 130;
        },
        4s);
    require(stalled.gaps == 0 && healthy.gaps == 0, "Transient stall silently discarded PCM");
    const auto stats = source.delivery();
    require(stats.queue_overflows == 0 && stats.flow_errors == 0,
            "Transient stall must remain within the PCM queue budget");
    require(stats.peak_queue_buffers >= 20 && stats.peak_queue_buffers <= 50
                && stats.peak_queue_bytes <= 48000,
            "Transient pressure was not exercised within the finite memory budget");
    std::cout << "transient PCM: gaps=0 peak_buffers=" << stats.peak_queue_buffers << '\n';
}

void persistent_backpressure()
{
    rkrobot::SharedAudioSource source(false, false);
    Consumer slow(source, false, true), healthy(source, false, false);
    GstMessage* failure = nullptr;
    wait_for(
        [&]
        {
            failure = slow.error();
            return failure != nullptr;
        },
        3s);
    const bool typed = rkrobot::is_pcm_consumer_limit(failure);
    gst_message_unref(failure);
    require(typed, "Stalled PCM consumer must produce a typed queue-limit failure");
    const auto before = healthy.buffers.load();
    wait_for(
        [&]
        {
            return healthy.buffers >= before + 50;
        },
        2s);
    require(healthy.gaps == 0, "Slow subscriber interrupted the healthy PCM consumer");
    require(healthy.error() == nullptr && slow.error() == nullptr,
            "Overflow must post once, only to the failed consumer");
    const auto stats = source.delivery();
    require(stats.queue_overflows == 1 && stats.flow_errors == 0,
            "Unexpected PCM overflow or flow error count");
    require(stats.peak_queue_buffers <= 50 && stats.peak_queue_bytes <= 48000,
            "Slow PCM consumer exceeded the hard memory budget");
    source.check();
    std::cout << "persistent PCM: isolated_overflows=1 healthy_gaps=0 peak_buffers="
              << stats.peak_queue_buffers << '\n';
}
} // namespace

int main()
{
    try
    {
        gst_init(nullptr, nullptr);
        transient_backpressure();
        persistent_backpressure();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
