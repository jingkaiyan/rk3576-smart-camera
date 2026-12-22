#pragma once
#include "thread_policy.hpp"
#include <gst/gst.h>

namespace rkrobot::threads {
inline void bind_tasks(GstElement* pipeline, Role role)
{
    auto* bus = gst_element_get_bus(pipeline);
    const auto key = g_quark_from_static_string("rk-cluster-task-policy");
    if (!g_object_get_qdata(G_OBJECT(bus), key)) {
        g_object_set_qdata(G_OBJECT(bus), key, GINT_TO_POINTER(1));
        gst_bus_enable_sync_message_emission(bus);
        g_signal_connect(bus, "sync-message::stream-status",
            G_CALLBACK(+[](GstBus*, GstMessage* message, gpointer data) {
                GstStreamStatusType status;
                GstElement* owner = nullptr;
                gst_message_parse_stream_status(message, &status, &owner);
                if (status == GST_STREAM_STATUS_TYPE_ENTER)
                    apply(static_cast<Role>(GPOINTER_TO_INT(data)));
                else if (status == GST_STREAM_STATUS_TYPE_LEAVE)
                    apply(Role::Ui, false); // Reused task-pool threads regain the default cluster.
            }), GINT_TO_POINTER(static_cast<int>(role)));
    }
    gst_object_unref(bus);
}
} // namespace rkrobot::threads
