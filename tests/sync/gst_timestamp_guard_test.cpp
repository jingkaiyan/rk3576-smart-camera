#include "gst_timestamp_guard.hpp"
#include <gst/app/gstappsrc.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

struct Pipeline
{
    GstElement* value{};

    ~Pipeline()
    {
        if (value)
        {
            gst_element_set_state(value, GST_STATE_NULL);
            gst_object_unref(value);
        }
    }
};

void push(GstElement* pipeline, const char* name, GstClockTime pts, bool discontinuity)
{
    auto* source = gst_bin_get_by_name(GST_BIN(pipeline), name);
    auto* buffer = gst_buffer_new_allocate(nullptr, 4, nullptr);
    GST_BUFFER_PTS(buffer) = pts;
    GST_BUFFER_DURATION(buffer) = GST_MSECOND;
    if (discontinuity)
    {
        GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
    }
    const auto flow = gst_app_src_push_buffer(GST_APP_SRC(source), buffer);
    gst_object_unref(source);
    require(flow == GST_FLOW_OK, "test buffer push failed");
}

template <class Predicate> void wait_for(Predicate predicate)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!predicate() && std::chrono::steady_clock::now() < end)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(predicate(), "timestamp guard pipeline deadline exceeded");
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    try
    {
        using rkrobot::TimestampFault;
        for (const auto expected : {TimestampFault::Missing,
                                    TimestampFault::Duplicate,
                                    TimestampFault::Backward,
                                    TimestampFault::ForwardJump,
                                    TimestampFault::Discontinuity})
        {
            std::atomic<unsigned> delivered{0};
            rkrobot::GstTimestampGuard guard;
            Pipeline pipeline;
            GError* error = nullptr;
            pipeline.value = gst_parse_launch("appsrc name=v format=time ! fakesink name=video "
                                              "signal-handoffs=true sync=true async=false "
                                              "appsrc name=a format=time ! fakesink name=audio "
                                              "signal-handoffs=true sync=false async=false",
                                              &error);
            const bool valid = !error && pipeline.value;
            g_clear_error(&error);
            require(valid, "test graph unavailable");
            for (const auto* name : {"video", "audio"})
            {
                auto* sink = gst_bin_get_by_name(GST_BIN(pipeline.value), name);
                g_signal_connect(sink,
                                 "handoff",
                                 G_CALLBACK(+[](GstElement*, GstBuffer*, GstPad*, gpointer data)
                                            {
                                                ++*static_cast<std::atomic<unsigned>*>(data);
                                            }),
                                 &delivered);
                gst_object_unref(sink);
            }
            guard.attach(pipeline.value);
            require(gst_element_set_state(pipeline.value, GST_STATE_PLAYING)
                        != GST_STATE_CHANGE_FAILURE,
                    "test graph failed to start");
            push(pipeline.value, "v", 100 * GST_MSECOND, true);
            push(pipeline.value, "a", 100 * GST_MSECOND, true);
            wait_for(
                [&]
                {
                    return delivered == 2;
                });
            auto pts = 200 * GST_MSECOND;
            if (expected == TimestampFault::Missing)
            {
                pts = GST_CLOCK_TIME_NONE;
            }
            if (expected == TimestampFault::Duplicate)
            {
                pts = 100 * GST_MSECOND;
            }
            if (expected == TimestampFault::Backward)
            {
                pts = 90 * GST_MSECOND;
            }
            if (expected == TimestampFault::ForwardJump)
            {
                pts = 3100 * GST_MSECOND;
            }
            push(pipeline.value, "v", pts, expected == TimestampFault::Discontinuity);
            wait_for(
                [&]
                {
                    return guard.snapshot().fault == expected;
                });
            push(pipeline.value, "a", 200 * GST_MSECOND, false);
            wait_for(
                [&]
                {
                    return guard.snapshot().rejected >= 2;
                });
            require(delivered == 2, "bad timestamp reached a consumer");
            gst_element_set_state(pipeline.value, GST_STATE_NULL);
        }
        std::cout << "Decoded-pad timestamp barrier contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
