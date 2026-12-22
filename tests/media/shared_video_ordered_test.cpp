#include "shared_video_source.hpp"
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

void require(bool value, const char* text)
{
    if (!value)
    {
        throw std::runtime_error(text);
    }
}

template <class Predicate> void wait_for(Predicate ready, std::chrono::milliseconds budget)
{
    const auto end = std::chrono::steady_clock::now() + budget;
    while (!ready())
    {
        require(std::chrono::steady_clock::now() < end, "Ordered video test timed out");
        std::this_thread::sleep_for(5ms);
    }
}

class Consumer
{
  public:
    std::atomic<unsigned> buffers{0}, gaps{0};

    Consumer(rkrobot::SharedVideoSource& source,
             rkrobot::SharedDeliveryPolicy policy,
             bool transient,
             bool slow)
        : transient_(transient)
    {
        const char* graph = slow ? "appsrc name=camera ! identity sleep-time=100000 ! fakesink "
                                   "name=out sync=false async=false signal-handoffs=true"
                                 : "appsrc name=camera ! fakesink name=out sync=false async=false "
                                   "signal-handoffs=true";
        GError* error = nullptr;
        pipeline_ = gst_parse_launch(graph, &error);
        const bool valid = pipeline_ && !error;
        g_clear_error(&error);
        require(valid, "Video fixture unavailable");
        source.attach(pipeline_, policy);
        auto* sink = gst_bin_get_by_name(GST_BIN(pipeline_), "out");
        g_signal_connect(sink, "handoff", G_CALLBACK(receive), this);
        gst_object_unref(sink);
        require(gst_element_set_state(pipeline_, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "Video fixture failed to start");
    }

    ~Consumer()
    {
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        gst_object_unref(pipeline_);
    }

    GstMessage* error()
    {
        auto* bus = gst_element_get_bus(pipeline_);
        auto* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        gst_object_unref(bus);
        return message;
    }

  private:
    GstElement* pipeline_{};
    bool transient_;
    GstClockTime expected_{GST_CLOCK_TIME_NONE};

    static void receive(GstElement*, GstBuffer* buffer, GstPad*, gpointer data)
    {
        auto& self = *static_cast<Consumer*>(data);
        const auto pts = GST_BUFFER_PTS(buffer), duration = GST_BUFFER_DURATION(buffer);
        if (!GST_CLOCK_TIME_IS_VALID(pts) || !GST_CLOCK_TIME_IS_VALID(duration)
            || (GST_CLOCK_TIME_IS_VALID(self.expected_) && pts > self.expected_ + 1000))
        {
            ++self.gaps;
        }
        self.expected_ = pts + duration;
        if (++self.buffers == 1 && self.transient_)
        {
            std::this_thread::sleep_for(350ms);
        }
    }
};

void transient()
{
    rkrobot::SharedVideoSource source(false);
    Consumer ordered(source, rkrobot::SharedDeliveryPolicy::Ordered, true, false);
    Consumer latest(source, rkrobot::SharedDeliveryPolicy::LatestFrame, true, false);
    wait_for(
        [&]
        {
            return ordered.buffers >= 45 && latest.buffers >= 30;
        },
        3s);
    require(ordered.gaps == 0 && latest.gaps > 0,
            "Latest preview and ordered media policies did not preserve their distinct semantics");
    const auto status = source.snapshot();
    require(status.ordered_queue_overflows == 0 && status.ordered_video_peak >= 8
                && status.ordered_video_peak <= 16,
            "Transient video pressure did not exercise the bounded FIFO");
}

void persistent()
{
    rkrobot::SharedVideoSource source(false);
    Consumer slow(source, rkrobot::SharedDeliveryPolicy::Ordered, false, true);
    Consumer healthy(source, rkrobot::SharedDeliveryPolicy::Ordered, false, false);
    GstMessage* failure = nullptr;
    wait_for(
        [&]
        {
            failure = slow.error();
            return failure != nullptr;
        },
        3s);
    const bool typed = rkrobot::is_raw_consumer_limit(failure);
    gst_message_unref(failure);
    require(typed, "Persistent raw overflow was not explicitly attributed");
    const auto before = healthy.buffers.load();
    wait_for(
        [&]
        {
            return healthy.buffers >= before + 12;
        },
        1s);
    require(healthy.gaps == 0 && source.snapshot().ordered_queue_overflows == 1,
            "Slow consumer interrupted the healthy input or reported repeated overflow");
    source.check();
}
} // namespace

int main()
{
    try
    {
        gst_init(nullptr, nullptr);
        transient();
        persistent();
        std::cout << "ordered video: transient FIFO preserved; persistent overflow isolated\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
