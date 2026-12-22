#include "shared_video_source.hpp"
#include "gst_stalled_consumer.hpp"
#include "gst_network_error.hpp"
#include "media_stream.hpp"
#include <gst/app/gstappsink.h>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
using Clock = std::chrono::steady_clock;

void require(bool value, const char* text)
{
    if (!value)
    {
        throw std::runtime_error(text);
    }
}

struct Branch
{
    GstElement* pipeline{};
    GstElement* sink{};
    GstElement* audio{};

    ~Branch()
    {
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
        }
        if (sink)
        {
            gst_object_unref(sink);
        }
        if (audio)
        {
            gst_object_unref(audio);
        }
        if (pipeline)
        {
            gst_object_unref(pipeline);
        }
    }

    void start(const std::shared_ptr<rkrobot::SharedVideoSource>& source)
    {
        GError* error = nullptr;
        pipeline = gst_parse_launch(
            "appsrc name=camera ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 "
            "leaky=downstream ! appsink name=sample sync=false max-buffers=1 drop=true "
            "appsrc name=microphone ! appsink name=pcm sync=false max-buffers=1 drop=true",
            &error);
        const bool valid = !error && pipeline;
        g_clear_error(&error);
        require(valid, "Consumer pipeline unavailable");
        sink = gst_bin_get_by_name(GST_BIN(pipeline), "sample");
        require(sink, "Consumer appsink missing");
        source->attach(pipeline);
        source->attach_audio(pipeline);
        audio = gst_bin_get_by_name(GST_BIN(pipeline), "pcm");
        require(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "Consumer could not start");
    }

    void receive(rkrobot::SharedVideoSource& source)
    {
        unsigned count = 0;
        unsigned audio_count = 0;
        GstClockTime previous = GST_CLOCK_TIME_NONE;
        GstClockTime previous_audio = GST_CLOCK_TIME_NONE;
        const auto deadline = Clock::now() + std::chrono::seconds(6);
        while (count < 8 && Clock::now() < deadline)
        {
            source.check();
            auto* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 50 * GST_MSECOND);
            if (!sample)
            {
                continue;
            }
            auto* buffer = gst_sample_get_buffer(sample);
            const auto pts = GST_BUFFER_PTS(buffer);
            int width = 0, height = 0;
            const auto* shape = gst_caps_get_structure(gst_sample_get_caps(sample), 0);
            gst_structure_get_int(shape, "width", &width);
            gst_structure_get_int(shape, "height", &height);
            gst_sample_unref(sample);
            require(width == 640 && height == 480, "Decoded dimensions changed");
            require(GST_CLOCK_TIME_IS_VALID(pts) && pts < 3 * GST_SECOND,
                    "Transport timestamps were not rebased to consumer running time");
            require(!GST_CLOCK_TIME_IS_VALID(previous) || pts >= previous,
                    "Consumer PTS regressed");
            auto* pcm = gst_app_sink_try_pull_sample(GST_APP_SINK(audio), 0);
            if (pcm)
            {
                const auto stamp = GST_BUFFER_PTS(gst_sample_get_buffer(pcm));
                const auto* format = gst_caps_get_structure(gst_sample_get_caps(pcm), 0);
                int rate = 0, channels = 0;
                gst_structure_get_int(format, "rate", &rate);
                gst_structure_get_int(format, "channels", &channels);
                require(rate == 48000 && channels == 1
                            && std::string(gst_structure_get_string(format, "format")) == "S16LE",
                        "Network PCM format mismatch");
                require(GST_CLOCK_TIME_IS_VALID(stamp) && stamp < 3 * GST_SECOND,
                        "Audio PTS was not rebased");
                require(!GST_CLOCK_TIME_IS_VALID(previous_audio) || stamp >= previous_audio,
                        "Consumer PCM PTS regressed");
                previous_audio = stamp;
                gst_sample_unref(pcm);
                ++audio_count;
            }
            previous = pts;
            ++count;
        }
        require(audio_count > 0, "Network PCM consumer made no progress");
        require(count == 8, "Decoded consumer made insufficient progress");
        source.check();
        const auto latency = source.snapshot().delivery_latency_ns;
        for (const auto* name : {"camera", "microphone"})
        {
            auto* input = gst_bin_get_by_name(GST_BIN(pipeline), name);
            gint64 declared = -1;
            g_object_get(input, "min-latency", &declared, nullptr);
            gst_object_unref(input);
            require(declared >= 0 && static_cast<std::uint64_t>(declared) == latency,
                    "Video/PCM appsrc did not inherit the same delivery latency");
        }
        const auto timeline = source.snapshot().timeline;
        require(timeline.video.samples >= count && timeline.audio.samples > 0,
                "Decoded input timeline did not observe both tracks");
        require(timeline.video.regressions == 0 && timeline.audio.regressions == 0,
                "Decoded input running timestamps regressed");
    }
};

using StalledBranch = rkrobot::GstStalledConsumer;
} // namespace

int main(int argc, char* argv[])
{
    gst_init(&argc, &argv);
    require(rkrobot::retryable_network_input_error(
                GST_STREAM_ERROR, GST_STREAM_ERROR_WRONG_TYPE, "h265parse", 0),
            "Empty startup parser must be retryable");
    require(!rkrobot::retryable_network_input_error(
                GST_STREAM_ERROR, GST_STREAM_ERROR_WRONG_TYPE, "h265parse", 1),
            "Established wrong-type error remains terminal");
    require(rkrobot::retryable_network_input_error(
                GST_STREAM_ERROR, GST_STREAM_ERROR_DECODE, "h265parse", 0),
            "Incomplete replacement GOP must be retryable before its first frame");
    require(!rkrobot::retryable_network_input_error(
                GST_STREAM_ERROR, GST_STREAM_ERROR_DECODE, "h265parse", 1),
            "Established-stream decode failure must not be reclassified");
    require(!rkrobot::retryable_network_input_error(
                GST_STREAM_ERROR, GST_STREAM_ERROR_FORMAT, "h265parse", 0),
            "Unsupported format must remain terminal");
    require(!rkrobot::retryable_network_input_error(
                GST_STREAM_ERROR, GST_STREAM_ERROR_DECODE, "mppvideodec", 0),
            "Decoder failures must remain terminal");

    if (argc != 3 && argc != 4)
    {
        return 2;
    }
    try
    {
        const bool expect_loss = std::string(argv[2]) == "loss";
        rkrobot::StreamOptions options;
        options.direction = rkrobot::StreamDirection::Pull;
        options.endpoint = argv[1];
        const bool hardware = argc == 4 && std::string(argv[3]) == "--k7";
        require(argc == 3 || hardware, "Unknown network test backend");
        if (hardware)
        {
            options.capture.input = rkrobot::RecordingInput::K7Imx415;
        }
        const auto timing =
            rkrobot::validate_stream_options(options) == rkrobot::StreamProtocol::Srt
                ? rkrobot::SrtTiming::PreservePts
                : rkrobot::SrtTiming::RecoverFromPcr;
        auto source = std::make_shared<rkrobot::SharedVideoSource>(options, timing);
        require(!source->camera() && source->nv12() == hardware,
                "Host network source was mistaken for hardware");
        for (int generation = 0; generation < 2; ++generation)
        {
            {
                Branch consumer;
                consumer.start(source);
                const auto before = source->snapshot();
                auto release_begin = Clock::now();
                {
                    StalledBranch stalled;
                    stalled.start(source);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
                    consumer.receive(*source);
                    const auto progressed = source->snapshot();
                    require(progressed.frames >= before.frames + 20
                                && progressed.audio_frames >= before.audio_frames + 20,
                            "Stalled subscriber stopped healthy source progress");
                    stalled.check_bounds();
                    release_begin = Clock::now();
                }
                const auto release_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            Clock::now() - release_begin)
                                            .count();
                require(release_ms < 1000, "Stalled subscriber teardown exceeded one second");
                require(source->snapshot().subscribers == 1
                            && source->snapshot().audio_subscribers == 1,
                        "Stalled subscriber survived teardown");
                consumer.receive(*source);
            }
            require(source->snapshot().subscribers == 0
                        && source->snapshot().audio_subscribers == 0,
                    "Consumer release leaked a subscription");
        }
        const auto state = source->snapshot();
        require(state.audio_frames > 0 && state.frames > 0
                    && state.decoder == (hardware ? "mppvideodec" : "avdec_h265"),
                "Both decoded tracks must progress");
        require(state.delivery_errors == 0, "Decoded distribution failed");
        if (!expect_loss)
        {
            source->quiesce_network();
            const auto before = source->snapshot();
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            const auto after = source->snapshot();
            require(before.frames == after.frames && before.audio_frames == after.audio_frames,
                    "quiesced input continued delivery");
            bool rejected = false;
            try
            {
                Branch stale;
                stale.start(source);
            }
            catch (const std::exception&)
            {
                rejected = true;
            }
            require(rejected, "quiesced input accepted a new subscriber");
        }
        std::cout << "NETWORK_RECEIVING" << std::endl;
        if (expect_loss)
        {
            bool detected = false;
            const auto deadline = Clock::now() + std::chrono::seconds(7);
            while (Clock::now() < deadline)
            {
                try
                {
                    source->check();
                }
                catch (const std::exception&)
                {
                    detected = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            require(detected, "Transport loss was not detected within the deadline");
        }
        require(source->close(), "Network source failed to close");
        std::cout
            << "PASS decoded fanout/rebased PTS/resubscribe/audio/progress/loss/blocked-consumer"
            << std::endl;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    gst_deinit();
    return 0;
}
