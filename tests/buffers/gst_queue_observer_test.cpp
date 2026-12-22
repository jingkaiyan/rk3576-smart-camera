#include "gst_queue_observer.hpp"
#include <iostream>
#include <stdexcept>

void require(bool value)
{
    if (!value)
    {
        throw std::runtime_error("Queue accounting failed");
    }
}

rkrobot::QueueObservation run(bool slow, bool leaky = true)
{
    std::string graph = "videotestsrc num-buffers=120 ! queue name=q ! fakesink sync=false";
    if (slow)
    {
        graph = "videotestsrc num-buffers=120 ! queue name=q max-size-buffers=2 max-size-time=0 "
                "max-size-bytes=0 ";
        if (leaky)
        {
            graph += "leaky=downstream ";
        }
        graph += "! identity sleep-time=20000 ! fakesink sync=false";
    }
    auto* pipeline = gst_parse_launch(graph.c_str(), nullptr);
    require(pipeline);
    auto* queue = gst_bin_get_by_name(GST_BIN(pipeline), "q");
    rkrobot::GstQueueObserver observer;
    observer.attach(queue);
    gst_object_unref(queue);
    require(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
    auto* bus = gst_element_get_bus(pipeline);
    auto* message = gst_bus_timed_pop_filtered(
        bus, 10 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    require(message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS);
    const auto drained = observer.snapshot();
    require(drained.input == 120 && drained.output <= 120 && drained.pending == 0);
    if (slow)
    {
        require(drained.overruns > 0);
    }
    require(slow && leaky ? drained.output < 120 : drained.output == 120);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    observer.detach();
    require(observer.snapshot().input == drained.input);
    // Reuse resets generation counters, never inherits a previous pipeline's loss.
    queue = gst_bin_get_by_name(GST_BIN(pipeline), "q");
    observer.attach(queue);
    gst_object_unref(queue);
    require(observer.snapshot().input == 0);
    observer.detach();
    gst_message_unref(message);
    gst_object_unref(bus);
    gst_object_unref(pipeline);
    return drained;
}

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    try
    {
        const auto exact = run(false), slow = run(true), backpressure = run(true, false);
        std::cout << "No-loss " << exact.input << "/" << exact.output
                  << "; slow consumer input=" << slow.input << " output=" << slow.output
                  << " overruns=" << slow.overruns << "; backpressure=" << backpressure.input << "/"
                  << backpressure.output << " overruns=" << backpressure.overruns << '\n';
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what();
        return 1;
    }
    gst_deinit();
}
