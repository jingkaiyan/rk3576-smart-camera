#include "gst_rtsp_track_router.hpp"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace
{
void require(bool value)
{
    if (!value)
    {
        throw std::runtime_error("RTSP routing contract failed");
    }
}

GstPad* source_pad(const char* name, const char* description)
{
    auto* pad = gst_pad_new(name, GST_PAD_SRC);
    require(gst_pad_set_active(pad, TRUE));
    auto* caps = gst_caps_from_string(description);
    auto* event = gst_event_new_caps(caps);
    require(gst_pad_store_sticky_event(pad, event) == GST_FLOW_OK);
    gst_event_unref(event);
    gst_caps_unref(caps);
    return pad;
}

void run()
{
    rkrobot::GstRtspTrackRouter router;
    const auto release = [](GstElement* value)
    {
        gst_element_set_state(value, GST_STATE_NULL);
        gst_object_unref(value);
    };
    std::unique_ptr<GstElement, decltype(release)> pipeline(gst_pipeline_new(nullptr), release);
    auto* source = gst_bin_new("input");
    auto* video_queue = gst_element_factory_make("queue", "video_input");
    auto* audio_queue = gst_element_factory_make("queue", "audio_input");
    require(source && video_queue && audio_queue);
    gst_bin_add_many(GST_BIN(pipeline.get()), source, video_queue, audio_queue, nullptr);
    require(router.attach(pipeline.get(), rkrobot::RtspAudioCodec::Aac));
    require(!router.attach(pipeline.get(), rkrobot::RtspAudioCodec::Aac));
    auto* video = source_pad(
        "video", "application/x-rtp,media=video,encoding-name=H265,payload=96,clock-rate=90000");
    auto* audio = source_pad(
        "audio",
        "application/x-rtp,media=audio,encoding-name=MPEG4-GENERIC,payload=96,clock-rate=48000");
    bool video_added = false, audio_added = false;
    std::thread v(
        [&]
        {
            video_added = gst_element_add_pad(source, video);
        });
    std::thread a(
        [&]
        {
            audio_added = gst_element_add_pad(source, audio);
        });
    v.join();
    a.join();
    require(video_added && audio_added);
    const auto linked = router.snapshot();
    require(linked.video == 1 && linked.audio == 1 && !linked.rejected && !linked.link_errors);
    for (const auto pair : {std::make_pair(video, video_queue), std::make_pair(audio, audio_queue)})
    {
        auto* peer = gst_pad_get_peer(pair.first);
        auto* sink = gst_element_get_static_pad(pair.second, "sink");
        require(peer == sink);
        gst_object_unref(peer);
        gst_object_unref(sink);
    }
    auto* duplicate =
        source_pad("duplicate", "application/x-rtp,media=audio,encoding-name=MPEG4-GENERIC");
    require(gst_element_add_pad(source, duplicate));
    require(router.snapshot().link_errors == 1);
    auto* unsupported = source_pad("other", "application/x-rtp,media=audio,encoding-name=OPUS");
    require(gst_element_add_pad(source, unsupported));
    require(router.snapshot().rejected == 1);
    auto* unknown = gst_pad_new("unknown", GST_PAD_SRC);
    require(gst_element_add_pad(source, unknown));
    require(router.snapshot().rejected == 2);
}
} // namespace

int main()
{
    gst_init(nullptr, nullptr);
    try
    {
        for (unsigned iteration = 0; iteration < 50; ++iteration)
        {
            run();
        }
        std::cout << "RTSP router: concurrent equal-payload tracks, duplicate and unsupported pads "
                     "passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
