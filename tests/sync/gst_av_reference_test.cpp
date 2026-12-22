#include "gst_av_sync_measurement.hpp"
#include <gst/app/gstappsrc.h>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace
{
void require(bool condition)
{
    if (!condition)
    {
        throw std::runtime_error("Reference timestamp contract failed");
    }
}

rkrobot::GstAvSyncSnapshot measure(rkrobot::GstAvTimestampBasis basis,
                                   bool add_reference,
                                   const char* domain = "timestamp/x-ntp")
{
    rkrobot::GstAvSyncMeasurement observation(basis);
    const auto release = [](GstElement* value)
    {
        gst_element_set_state(value, GST_STATE_NULL);
        gst_object_unref(value);
    };
    GError* error = nullptr;
    std::unique_ptr<GstElement, decltype(release)> pipeline(
        gst_parse_launch("appsrc name=v format=time "
                         "caps=video/x-raw,format=GRAY8,width=64,height=64,framerate=10/1 ! "
                         "fakesink name=video signal-handoffs=true sync=false async=false "
                         "appsrc name=a format=time "
                         "caps=audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! "
                         "fakesink name=audio signal-handoffs=true sync=false async=false",
                         &error),
        release);
    require(!error && pipeline);
    observation.attach(pipeline.get());
    require(gst_element_set_state(pipeline.get(), GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
    auto* video = gst_bin_get_by_name(GST_BIN(pipeline.get()), "v");
    auto* audio = gst_bin_get_by_name(GST_BIN(pipeline.get()), "a");
    auto* reference = gst_caps_from_string(domain);
    constexpr GstClockTime epoch = 4'000'000'000ULL * GST_SECOND;
    for (const int ms : {0, 1000, 1100, 3000, 3100, 5000, 5100})
    {
        const bool active = ms == 1000 || ms == 3000 || ms == 5000;
        for (const bool sound : {false, true})
        {
            const std::size_t size = sound ? 3840 * 2 : 64 * 64;
            auto* buffer = gst_buffer_new_allocate(nullptr, size, nullptr);
            GstMapInfo map{};
            require(gst_buffer_map(buffer, &map, GST_MAP_WRITE));
            if (sound)
            {
                for (unsigned index = 0; index < 3840; ++index)
                {
                    const auto sample = static_cast<std::int16_t>(
                        active ? 20000 * std::sin(2 * 3.141592653589793 * index / 48) : 0);
                    GST_WRITE_UINT16_LE(map.data + 2 * index, static_cast<std::uint16_t>(sample));
                }
            }
            else
            {
                std::memset(map.data, active ? 235 : 16, size);
            }
            gst_buffer_unmap(buffer, &map);
            // Deliberately wrong receive timeline; sender reference remains aligned.
            GST_BUFFER_PTS(buffer) = (ms + (sound ? 500 : 0)) * GST_MSECOND;
            GST_BUFFER_DURATION(buffer) = 80 * GST_MSECOND;
            if (add_reference)
            {
                require(gst_buffer_add_reference_timestamp_meta(
                    buffer, reference, epoch + ms * GST_MSECOND, GST_BUFFER_DURATION(buffer)));
            }
            require(gst_app_src_push_buffer(GST_APP_SRC(sound ? audio : video), buffer)
                    == GST_FLOW_OK);
        }
    }
    gst_caps_unref(reference);
    require(gst_app_src_end_of_stream(GST_APP_SRC(video)) == GST_FLOW_OK);
    require(gst_app_src_end_of_stream(GST_APP_SRC(audio)) == GST_FLOW_OK);
    gst_object_unref(video);
    gst_object_unref(audio);
    auto* bus = gst_element_get_bus(pipeline.get());
    auto* message = gst_bus_timed_pop_filtered(
        bus, 5 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    const bool complete = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
    if (message)
    {
        gst_message_unref(message);
    }
    gst_object_unref(bus);
    require(complete);
    gst_element_set_state(pipeline.get(), GST_STATE_NULL);
    return observation.snapshot(0, 40);
}
} // namespace

int main()
{
    gst_init(nullptr, nullptr);
    try
    {
        using Basis = rkrobot::GstAvTimestampBasis;
        const auto running = measure(Basis::RunningTime, true);
        require(!running.content.passed && running.content.maximum_error_ms
                && *running.content.maximum_error_ms >= 499);
        const auto sender = measure(Basis::SenderNtpReference, true);
        require(sender.content.passed && sender.content.maximum_error_ms
                && *sender.content.maximum_error_ms < 1);
        const auto missing = measure(Basis::SenderNtpReference, false);
        require(!missing.content.passed && !missing.content.maximum_error_ms
                && missing.video_missing_reference == 7 && missing.audio_missing_reference == 7);
        bool rejected = false;
        try
        {
            measure(Basis::SenderNtpReference, true, "timestamp/x-unix");
        }
        catch (const std::runtime_error&)
        {
            rejected = true;
        }
        require(rejected);
        std::cout
            << "Reference clock: independent of receive PTS; missing/domain mismatch rejected\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
