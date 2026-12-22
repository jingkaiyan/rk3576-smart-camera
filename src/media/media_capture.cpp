#include "media_capture.hpp"
#include "shared_video_encoder.hpp"
#include "shared_audio_source.hpp"
#include "shared_video_source.hpp"
#include <stdexcept>

namespace rkrobot
{
int acquire_camera_lease(const CaptureSettings& settings)
{
    if (settings.input != RecordingInput::K7Imx415 || settings.shared_video)
    {
        return -1;
    }
    return acquire_k7_camera_lease(settings.camera_device);
}

void configure_capture_sources(GstElement* pipeline, const CaptureSettings& settings)
{
    if (settings.shared_encoder)
    {
        if (!settings.shared_encoder->owns(settings.shared_video))
        {
            throw std::invalid_argument("Shared H265 source identity mismatch");
        }
        settings.shared_encoder->attach(pipeline);
    }
    if (settings.shared_video && !settings.shared_encoder)
    {
        const bool network = settings.shared_video->network();
        if (network != settings.network_audio
            || (!network
                && settings.shared_video->camera() != (settings.input == RecordingInput::K7Imx415))
            || (network
                && settings.shared_video->nv12() != (settings.input == RecordingInput::K7Imx415)))
        {
            throw std::runtime_error("shared video input kind mismatch");
        }
        settings.shared_video->attach(
            pipeline, network ? SharedDeliveryPolicy::Ordered : SharedDeliveryPolicy::LatestFrame);
    }
    if (settings.network_audio)
    {
        settings.shared_video->attach_audio(pipeline, SharedDeliveryPolicy::Ordered);
        return;
    }
    if (settings.shared_audio)
    {
        settings.shared_audio->attach(pipeline);
        if (settings.input == RecordingInput::K7Imx415 && !settings.shared_video)
        {
            auto* camera = gst_bin_get_by_name(GST_BIN(pipeline), "camera");
            if (!camera)
            {
                throw std::runtime_error("missing camera source");
            }
            g_object_set(camera, "device", settings.camera_device.c_str(), nullptr);
            gst_object_unref(camera);
        }
        return;
    }
    if (settings.input != RecordingInput::K7Imx415)
    {
        return;
    }
    auto* camera =
        settings.shared_video ? nullptr : gst_bin_get_by_name(GST_BIN(pipeline), "camera");
    auto* microphone = gst_bin_get_by_name(GST_BIN(pipeline), "microphone");
    if (camera)
    {
        g_object_set(camera, "device", settings.camera_device.c_str(), nullptr);
    }
    if (microphone)
    {
        g_object_set(microphone, "device", "hw:CARD=rockchipes8388,DEV=0", nullptr);
    }
    const bool valid = (camera || settings.shared_video) && microphone;
    if (camera)
    {
        gst_object_unref(camera);
    }
    if (microphone)
    {
        gst_object_unref(microphone);
    }
    if (!valid)
    {
        throw std::runtime_error("missing capture source");
    }
}
} // namespace rkrobot
