#pragma once
#include <gst/gst.h>


namespace rkrobot {
// Use the ISP sequence before videorate rewrites offsets. Never hold a frame
// to align phases. The 4K branch never passes through this filter.
inline unsigned aux_period()
{
    return g_strcmp0(g_getenv("K7_AUX_RATE"), "20") == 0 ? 3u : 2u;
}

inline bool split_aux_phase(GstElement* pipeline, bool encoder)
{
    auto* source = gst_bin_get_by_name(GST_BIN(pipeline), "shared_aux");
    if (!source) return false;
    auto* pad = gst_element_get_static_pad(source, "src");
    gst_object_unref(source);
    if (!pad) return false;
    const auto id = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER,
        [](GstPad*, GstPadProbeInfo* info, gpointer phase) {
            auto* b = GST_PAD_PROBE_INFO_BUFFER(info);
            if (!GST_BUFFER_OFFSET_IS_VALID(b)) return GST_PAD_PROBE_OK;
            return (GST_BUFFER_OFFSET(b) % (GPOINTER_TO_UINT(phase) >> 1)) == (GPOINTER_TO_UINT(phase) & 1u)
                   ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
        }, GUINT_TO_POINTER((aux_period() << 1) | unsigned(encoder)), nullptr);
    gst_object_unref(pad);
    return id != 0;
}
}
