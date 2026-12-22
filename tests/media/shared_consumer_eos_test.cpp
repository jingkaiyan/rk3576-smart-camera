#include "media_input_gate.hpp"
#include "shared_audio_source.hpp"
#include "shared_video_source.hpp"
#include <gst/gst.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

struct Consumer
{
    GstElement* pipeline{};
    std::atomic<unsigned> video{0}, audio{0};

    Consumer()
    {
        GError* error = nullptr;
        pipeline = gst_parse_launch("appsrc name=camera ! fakesink name=v sync=false async=false "
                                    "signal-handoffs=true appsrc name=microphone ! "
                                    "fakesink name=a sync=false async=false signal-handoffs=true",
                                    &error);
        require(pipeline && !error, "Consumer graph unavailable");
        for (const auto* name : {"v", "a"})
        {
            auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), name);
            auto* counter = name[0] == 'v' ? &video : &audio;
            g_signal_connect(sink, "handoff", G_CALLBACK(count), counter);
            gst_object_unref(sink);
        }
    }

    static void count(GstElement*, GstBuffer*, GstPad*, gpointer value)
    {
        ++*static_cast<std::atomic<unsigned>*>(value);
    }

    void start()
    {
        require(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "Consumer start failed");
    }

    ~Consumer()
    {
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(pipeline);
        }
    }
};
} // namespace

int main()
{
    try
    {
        gst_init(nullptr, nullptr);
        rkrobot::SharedVideoSource video(false);
        rkrobot::SharedAudioSource audio(false, false);
        Consumer first, second;
        video.attach(first.pipeline);
        video.attach(second.pipeline);
        audio.attach(first.pipeline);
        audio.attach(second.pipeline);
        first.start();
        second.start();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (first.video < 15 || second.audio < 30)
        {
            require(std::chrono::steady_clock::now() < deadline, "Initial media did not progress");
            video.check();
            audio.check();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        rkrobot::seal_media_inputs(first.pipeline);
        require(gst_element_send_event(first.pipeline, gst_event_new_eos()),
                "Consumer EOS rejected");
        auto* bus = gst_element_get_bus(first.pipeline);
        auto* message = gst_bus_timed_pop_filtered(
            bus, 2 * GST_SECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        const bool ended = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
        if (message)
        {
            gst_message_unref(message);
        }
        gst_object_unref(bus);
        require(ended, "Consumer did not reach EOS");
        const auto first_video = first.video.load(), first_audio = first.audio.load();
        const auto second_video = second.video.load(), second_audio = second.audio.load();
        // Retain the ended pipeline PLAYING beyond the 500ms PCM queue limit.
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        video.check();
        audio.check();
        require(first.video == first_video && first.audio == first_audio,
                "Ended consumer accepted late buffers");
        require(second.video > second_video + 20 && second.audio > second_audio + 70,
                "Ending one consumer stopped its peer");
        require(video.snapshot().delivery_errors == 0 && audio.delivery().queue_overflows == 0
                    && audio.delivery().flow_errors == 0,
                "EOS caused a false backpressure fault");
        std::cout << "PASS: EOS consumer sealed, peer continues, no post-EOS PCM overflow\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
