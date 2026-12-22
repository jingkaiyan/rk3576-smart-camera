#include "shared_video_source.hpp"
#include "shared_audio_source.hpp"
#include "media_recorder.hpp"
#include <gst/gst.h>
#include <atomic>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace
{
using namespace rkrobot;

void require(bool value, const std::string& detail)
{
    if (!value)
    {
        throw std::runtime_error(detail);
    }
}

void wait_ms(unsigned ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

struct Consumer
{
    GstElement* pipeline{nullptr};
    std::atomic<unsigned> frames{0};
    std::atomic<unsigned> timestamp_errors{0};
    std::atomic<GstClockTime> first{GST_CLOCK_TIME_NONE};
    GstClockTime previous{GST_CLOCK_TIME_NONE};

    Consumer(SharedVideoSource& source, bool slow)
    {
        const std::string graph =
            "appsrc name=camera ! identity sleep-time=" + std::to_string(slow ? 150000 : 0)
            + " ! fakesink name=out sync=false async=false signal-handoffs=true "
              "enable-last-sample=false";
        pipeline = gst_parse_launch(graph.c_str(), nullptr);
        require(pipeline != nullptr, "consumer graph failed");
        source.attach(pipeline);
        auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), "out");
        g_signal_connect(sink, "handoff", G_CALLBACK(handoff), this);
        gst_object_unref(sink);
        require(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "consumer start failed");
    }

    ~Consumer()
    {
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
    }

    static void handoff(GstElement*, GstBuffer* buffer, GstPad*, gpointer value)
    {
        auto& self = *static_cast<Consumer*>(value);
        const auto pts = GST_BUFFER_PTS(buffer);
        if (!GST_CLOCK_TIME_IS_VALID(pts)
            || (GST_CLOCK_TIME_IS_VALID(self.previous) && pts < self.previous))
        {
            ++self.timestamp_errors;
        }
        if (self.frames == 0)
        {
            self.first = pts;
        }
        self.previous = pts;
        ++self.frames;
    }
};

void record(GstRecorder& recorder, unsigned sequence)
{
    const Operation operation{"shared-video-test", sequence, sequence};
    require(recorder.start(operation, Spec{150, 250, 0}), "record start rejected");
    const auto ready = Clock::now() + std::chrono::seconds(5);
    while (recorder.snapshot().phase != "Recording" && Clock::now() < ready)
    {
        recorder.poll();
        wait_ms(5);
    }
    require(recorder.snapshot().phase == "Recording", "record never started");
    wait_ms(250);
    require(recorder.stop(operation), "record stop rejected");
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (Clock::now() < deadline)
    {
        for (const auto& event : recorder.poll())
        {
            require(event.kind != EventKind::Failed, event.detail);
            if (event.kind == EventKind::Completed)
            {
                const auto state = recorder.snapshot();
                require(event.committed && state.encoded_video_buffers > 0
                            && state.encoded_audio_buffers > 0 && state.timestamp_errors == 0,
                        "recording commit or timestamps failed");
                return;
            }
        }
        wait_ms(5);
    }
    throw std::runtime_error("record completion timeout");
}
} // namespace

int main()
{
    try
    {
        const auto native = rkrobot::camera_profile("4k");
        for (const auto* retired : {"1080p88", "1080p90"})
        {
            bool rejected = false;
            try
            {
                rkrobot::camera_profile(retired);
            }
            catch (const std::invalid_argument&)
            {
                rejected = true;
            }
            require(rejected, "Retired RAW12 profile must be rejected");
        }
        require(rkrobot::camera_profile("1080p60").fps == 60
                    && rkrobot::camera_profile("1080p60").width == 1920
                    && rkrobot::camera_profile("4k30").fps == 30
                    && rkrobot::camera_profile("4k30").recording_bitrate_bps <= 20000000,
                "High-rate profile dimensions/rate/encoder bound changed");
        require(native.width == 3840 && native.height == 2160 && native.fps == 15,
                "Native profile lost its sensor dimensions or rate limit");
        require(native.recording_bitrate_bps
                    > rkrobot::camera_profile("1080p").recording_bitrate_bps,
                "Native recording must not inherit the preview bitrate");
        bool rejected = false;
        try
        {
            rkrobot::camera_profile("4k ! injected-element");
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected, "Untrusted profile text entered a pipeline");
        auto source = std::make_shared<rkrobot::SharedVideoSource>(false);
        Consumer fast(*source, false);
        {
            Consumer slow(*source, true);
            wait_ms(1100);
            source->check();
            require(fast.frames >= 20 && slow.frames > 0 && slow.frames < fast.frames,
                    "slow consumer blocked capture/fast consumer");
            auto* input = gst_bin_get_by_name(GST_BIN(slow.pipeline), "camera");
            guint64 buffers = 0;
            g_object_get(input, "current-level-buffers", &buffers, nullptr);
            gst_object_unref(input);
            require(buffers <= 2, "subscriber queue is unbounded");
        }
        {
            Consumer late(*source, false);
            wait_ms(250);
            require(late.frames > 0 && late.first < GST_SECOND / 2 && late.timestamp_errors == 0,
                    "late subscriber timestamps were not rebased");
        }
        char path[] = "/tmp/rksharedvideo-XXXXXX";
        require(::mkdtemp(path) != nullptr, "temporary directory unavailable");
        {
            rkrobot::RecorderOptions options;
            options.capture.shared_video = source;
            options.capture.shared_audio =
                std::make_shared<rkrobot::SharedAudioSource>(false, false);
            rkrobot::GstRecorder recorder(path, options);
            const auto before = fast.frames.load();
            record(recorder, 1);
            record(recorder, 2);
            require(fast.frames > before + 10 && fast.timestamp_errors == 0,
                    "recording interrupted preview");
        }
        for (const auto& entry : std::filesystem::directory_iterator(path))
        {
            std::filesystem::remove(entry.path());
        }
        std::filesystem::remove(path);
        std::cout
            << "shared video: slow-consumer isolation, late PTS and repeated recording passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
