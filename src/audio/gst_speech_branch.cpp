#include "gst_speech_branch.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <mutex>

namespace rkrobot
{
struct SpeechBranchGate::Impl
{
    mutable std::mutex mutex;
    std::shared_ptr<SpeechCapture> capture;
};

SpeechBranchGate::SpeechBranchGate(std::shared_ptr<SpeechCapture> capture)
    : impl_(std::make_unique<Impl>())
{
    impl_->capture = std::move(capture);
}

SpeechBranchGate::~SpeechBranchGate() = default;


namespace
{
struct BranchContext
{
    std::shared_ptr<SpeechBranchGate> gate;
};

void release(gpointer data)
{
    delete static_cast<BranchContext*>(data);
}

void release_signal(gpointer data, GClosure*)
{
    release(data);
}

void handoff(GstElement*, GstBuffer* buffer, GstPad* pad, gpointer data)
{
    static_cast<BranchContext*>(data)->gate->consume(buffer, pad);
}

GstPadProbeReturn event(GstPad*, GstPadProbeInfo* info, gpointer data)
{
    static_cast<BranchContext*>(data)->gate->event(GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info)));
    return GST_PAD_PROBE_OK;
}
} // namespace

void SpeechBranchGate::consume(GstBuffer* buffer, GstPad* pad)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto& context = *impl_;
    auto& capture = context.capture;
    GstMapInfo map{};
    bool mapped = false;
    try
    {
        auto* caps = gst_pad_get_current_caps(pad);
        bool valid = false;
        if (caps && gst_caps_is_fixed(caps))
        {
            auto* structure = gst_caps_get_structure(caps, 0);
            int rate = 0, channels = 0;
            const auto* format = gst_structure_get_string(structure, "format");
            valid = gst_structure_has_name(structure, "audio/x-raw")
                    && gst_structure_get_int(structure, "rate", &rate) && rate == 48000
                    && gst_structure_get_int(structure, "channels", &channels) && channels == 1
                    && format && std::strcmp(format, "S16LE") == 0;
        }
        if (caps)
        {
            gst_caps_unref(caps);
        }
        const auto pts = GST_BUFFER_PTS(buffer);
        mapped = gst_buffer_map(buffer, &map, GST_MAP_READ);
        if (!valid || !GST_CLOCK_TIME_IS_VALID(pts) || !mapped || map.size % 2 || map.size > 96000)
        {
            throw std::runtime_error("invalid speech branch buffer");
        }
        std::array<std::int16_t, 480> frame{};
        for (std::size_t offset = 0; offset < map.size / 2;)
        {
            const auto count = std::min(frame.size(), map.size / 2 - offset);
            for (std::size_t i = 0; i < count; ++i)
            {
                frame[i] =
                    static_cast<std::int16_t>(GST_READ_UINT16_LE(map.data + 2 * (offset + i)));
            }
            capture->push(frame.data(),
                          count,
                          pts + gst_util_uint64_scale(offset, GST_SECOND, 48000),
                          offset == 0 && GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT));
            offset += count;
        }
    }
    catch (...)
    {
        capture->error(); // Isolate VAD failure; preserve the continuous media branch.
    }
    if (mapped)
    {
        gst_buffer_unmap(buffer, &map);
    }
}

void SpeechBranchGate::event(GstEventType type)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto& context = *impl_;
    auto& capture = context.capture;
    try
    {
        if (type == GST_EVENT_EOS)
        {
            capture->finish();
        }
        else if (type == GST_EVENT_FLUSH_STOP)
        {
            capture->abort();
        }
    }
    catch (...)
    {
        capture->error();
    }
}

void attach_speech_branch(GstElement* pipeline,
                          const std::shared_ptr<SpeechCapture>& capture)
{
    if (!capture)
    {
        return;
    }
    auto gate = std::make_shared<SpeechBranchGate>(capture);
    auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), "speech_sink");
    if (!sink)
    {
        throw std::runtime_error("missing speech branch sink");
    }
    g_signal_connect_data(sink,
                          "handoff",
                          G_CALLBACK(handoff),
                          new BranchContext{gate},
                          release_signal,
                          GConnectFlags(0));
    auto* pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(
        pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, event, new BranchContext{gate}, release);
    gst_object_unref(pad);
    gst_object_unref(sink);
}
} // namespace rkrobot
