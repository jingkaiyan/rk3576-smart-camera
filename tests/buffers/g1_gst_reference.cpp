// External-library control. No project objects linked. Run with ASan/LSan.
#include <gst/gst.h>
#include <cstdlib>
#include <iostream>
#include <string>
int main(int argc, char** argv)
{
    if (argc != 3) return 2;
    const int cycles = std::atoi(argv[1]);
    if (cycles <= 0) return 2;
    gst_init(nullptr, nullptr);
    for (int i = 0; i < cycles; ++i) {
        GError* error = nullptr;
        auto* graph = gst_parse_launch(argv[2], &error);
        if (!graph || error) {
            if (error) { std::cerr << error->message; g_error_free(error); }
            if (graph) gst_object_unref(graph);
            return 2;
        }
        auto* bus = gst_element_get_bus(graph);
        gst_element_set_state(graph, GST_STATE_PLAYING);
        auto* msg = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND,
                        GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        const bool ok = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
        if (msg) gst_message_unref(msg);
        gst_object_unref(bus);
        gst_element_set_state(graph, GST_STATE_NULL);
        gst_object_unref(graph);
        if (!ok) return 3;
    }
    gst_deinit();
    std::cout << "completed=" << cycles << std::endl;
}
