#include "media_input_gate.hpp"
#include <gst/gst.h>
#include <stdexcept>

namespace rkrobot
{
std::shared_ptr<MediaInputGate> media_input_gate(GstElement* pipeline)
{
    if (!pipeline || !GST_IS_PIPELINE(pipeline))
    {
        throw std::invalid_argument("Input gate requires its consumer pipeline");
    }
    static const auto key = g_quark_from_static_string("rkrobot-media-input-gate");
    auto* holder =
        static_cast<std::shared_ptr<MediaInputGate>*>(g_object_get_qdata(G_OBJECT(pipeline), key));
    if (!holder)
    {
        holder = new std::shared_ptr<MediaInputGate>(std::make_shared<MediaInputGate>());
        g_object_set_qdata_full(G_OBJECT(pipeline),
                                key,
                                holder,
                                [](gpointer value)
                                {
                                    delete static_cast<std::shared_ptr<MediaInputGate>*>(value);
                                });
    }
    return *holder;
}

void seal_media_inputs(GstElement* pipeline)
{
    const auto gate = media_input_gate(pipeline);
    std::lock_guard<std::mutex> lock(gate->mutex);
    gate->sealed = true;
}
} // namespace rkrobot
