// Board acceptance only. Play five seconds of low-level pink noise through
// the same volume, stereo conversion, reference tap and sink as Qt.
#include "audio_output.hpp"
#include "speaker_reference.hpp"
#include <iostream>

int main()
{
    gst_init(nullptr, nullptr);
    GError* error = nullptr;
    auto graph = std::string("audiotestsrc wave=pink-noise volume=0.08 num-buffers=500 samplesperbuffer=480 ! ")
               + rkrobot::audio_output_config().graph("speaker", "test");
    auto* pipe = gst_parse_launch(graph.c_str(), &error);
    if (error || !pipe)
    {
        std::cerr << (error ? error->message : "No pipeline") << std::endl;
        return 1;
    }
    auto* sink = gst_bin_get_by_name(GST_BIN(pipe), "speaker");
    auto* pad = gst_element_get_static_pad(sink, "sink");
    rkrobot::SpeakerTap::attach(pad);
    gst_object_unref(pad);
    gst_object_unref(sink);
    auto* bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    auto* msg = gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND,
        GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    bool ok = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    if (msg && !ok)
    {
        gst_message_parse_error(msg, &error, nullptr);
        std::cerr << error->message << std::endl;
    }
    if (msg) gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    return ok ? 0 : 1;
}
