#include "jpeg_preview.hpp"
#include "shared_video_source.hpp"
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

void decode(const std::shared_ptr<const rkrobot::JpegFrame>& frame)
{
    GError* error = nullptr;
    auto* pipeline =
        gst_parse_launch("appsrc name=input caps=image/jpeg format=time ! jpegdec ! videoconvert ! "
                         "video/x-raw,format=RGB ! appsink name=result sync=false",
                         &error);
    require(!error && pipeline, "JPEG decoder fixture unavailable");
    auto* input = gst_bin_get_by_name(GST_BIN(pipeline), "input");
    auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), "result");
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    auto* buffer = gst_buffer_new_allocate(nullptr, frame->bytes.size(), nullptr);
    gst_buffer_fill(buffer, 0, frame->bytes.data(), frame->bytes.size());
    GST_BUFFER_PTS(buffer) = 0;
    gst_app_src_push_buffer(GST_APP_SRC(input), buffer);
    gst_app_src_end_of_stream(GST_APP_SRC(input));
    auto* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 2 * GST_SECOND);
    int width = 0, height = 0;
    bool white_range = false;
    if (sample)
    {
        const auto* caps = gst_sample_get_caps(sample);
        const auto* shape = gst_caps_get_structure(caps, 0);
        gst_structure_get_int(shape, "width", &width);
        gst_structure_get_int(shape, "height", &height);
        GstMapInfo pixels{};
        auto* decoded = gst_sample_get_buffer(sample);
        if (gst_buffer_map(decoded, &pixels, GST_MAP_READ))
        {
            white_range = pixels.size >= 3 && pixels.data[0] > 245 && pixels.data[1] > 245
                          && pixels.data[2] > 245;
            gst_buffer_unmap(decoded, &pixels);
        }
        gst_sample_unref(sample);
    }
    if (!sample)
    {
        auto* bus = gst_element_get_bus(pipeline);
        auto* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        if (message)
        {
            GError* reason = nullptr;
            gst_message_parse_error(message, &reason, nullptr);
            std::cerr << (reason ? reason->message : "JPEG decode failed") << '\n';
            g_clear_error(&reason);
            gst_message_unref(message);
        }
        gst_object_unref(bus);
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(input);
    gst_object_unref(sink);
    gst_object_unref(pipeline);
    require(width == 640 && height == 360, "Cached JPEG does not decode to 640x360");
    require(white_range, "JPEG white range was compressed by a limited-range YUV input");
}
} // namespace

int main(int argc, char* argv[])
{
    gst_init(&argc, &argv);
    try
    {
        auto source = std::make_shared<rkrobot::SharedVideoSource>(false);
        rkrobot::JpegPreview preview;
        for (int round = 0; round < 2; ++round)
        {
            preview.start(source);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (preview.state().frames < 3 && std::chrono::steady_clock::now() < deadline)
            {
                require(preview.state().error.empty(), "JPEG preview error");
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            const auto first = preview.state();
            require(first.latest && first.frames >= 3, "JPEG cache made no progress");
            decode(first.latest);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const auto second = preview.state();
            require(second.frames > first.frames && second.frames <= first.frames + 4,
                    "JPEG preview rate is not bounded");
            require(first.latest->sequence < second.latest->sequence,
                    "JPEG cache did not replace the latest frame");
            preview.stop();
            require(!preview.state().latest && source->snapshot().subscribers == 0,
                    "Stop leaked a frame/subscriber");
        }
        const auto before = source->snapshot().frames;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        require(source->snapshot().frames > before, "Web preview stopped the shared input");
        std::vector<GstElement*> clients;
        for (int index = 0; index < 5; ++index)
        {
            auto* pipeline = gst_parse_launch("appsrc name=camera ! fakesink", nullptr);
            source->attach(pipeline);
            clients.push_back(pipeline);
        }
        auto* extra = gst_parse_launch("appsrc name=camera ! fakesink", nullptr);
        bool rejected = false;
        try
        {
            source->attach(extra);
        }
        catch (const std::exception&)
        {
            rejected = true;
        }
        gst_object_unref(extra);
        for (auto* pipeline : clients)
        {
            gst_object_unref(pipeline);
        }
        require(rejected && source->snapshot().subscribers == 0,
                "Five-subscriber capacity contract failed");
        require(source->close(), "Source cleanup failed");
        std::cout << "PASS latest-only JPEG/decode/rate/restart/source ownership/capacity\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    gst_deinit();
    return 0;
}
