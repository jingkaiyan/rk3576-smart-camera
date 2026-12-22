#include "gst_encoded_consumer_limit.hpp"
#include "media_diagnostics.hpp"
#include <gst/gst.h>
#include <memory>
#include <algorithm>

namespace rkrobot
{
namespace
{
const char* domain_name(GQuark domain)
{
    if (domain == GST_CORE_ERROR)
    {
        return "core";
    }
    if (domain == GST_RESOURCE_ERROR)
    {
        return "resource";
    }
    if (domain == GST_STREAM_ERROR)
    {
        return "stream";
    }
    if (domain == GST_LIBRARY_ERROR)
    {
        return "library";
    }
    return "external";
}
} // namespace

MediaDiagnostic media_diagnostic(GstMessage* message)
{
    MediaDiagnostic diagnostic;
    if (!message)
    {
        return diagnostic;
    }
    GError* raw_error = nullptr;
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
    {
        gst_message_parse_error(message, &raw_error, nullptr);
    }
    else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_WARNING)
    {
        gst_message_parse_warning(message, &raw_error, nullptr);
    }
    else
    {
        return diagnostic;
    }

    const std::unique_ptr<GError, decltype(&g_error_free)> error(raw_error, g_error_free);
    if (error)
    {
        diagnostic.domain = domain_name(error->domain);
        diagnostic.code = error->code;
    }
    auto* source = GST_MESSAGE_SRC(message);
    if (source && GST_IS_ELEMENT(source))
    {
        auto* factory = gst_element_get_factory(GST_ELEMENT(source));
        if (factory)
        {
            diagnostic.factory = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
        }
    }
    if (is_encoded_consumer_limit(message))
    {
        diagnostic.reason = MediaFailureReason::EncodedConsumerQueueLimit;
    }
    if (is_pcm_consumer_limit(message))
    {
        diagnostic.reason = MediaFailureReason::PcmConsumerQueueLimit;
    }
    if (is_raw_consumer_limit(message))
    {
        diagnostic.reason = MediaFailureReason::RawConsumerQueueLimit;
    }
    return diagnostic;
}

bool NetworkQueueWatchdog::congested(bool at_limit, Time now)
{
    if (!at_limit)
    {
        full_since_.reset();
        return false;
    }
    if (!full_since_ || now < *full_since_)
    {
        full_since_ = now;
    }
    return now - *full_since_ >= std::chrono::milliseconds(500);
}

StreamNetworkSnapshot observe_stream_network(GstElement* pipeline, bool publishing)
{
    StreamNetworkSnapshot result;
    auto* queue = gst_bin_get_by_name(GST_BIN(pipeline), "network_queue");
    if (queue)
    {
        guint bytes = 0;
        g_object_get(queue,
                     "current-level-bytes",
                     &bytes,
                     "current-level-time",
                     &result.queue_time_ns,
                     nullptr);
        result.queue_bytes = bytes;
        gst_object_unref(queue);
    }
    auto* transport = gst_bin_get_by_name(GST_BIN(pipeline), "transport");
    if (!transport)
    {
        return result;
    }
    GstStructure* stats = nullptr;
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(transport), "stats"))
    {
        g_object_get(transport, "stats", &stats, nullptr);
    }
    gst_object_unref(transport);
    if (!stats)
    {
        return result;
    }
    const GstStructure* peer = stats;
    const auto* callers = gst_structure_get_value(stats, "callers");
    if (callers)
    {
        // GStreamer 1.22 exposes listener peers as a boxed GValueArray.
        const auto* array = static_cast<const GValueArray*>(g_value_get_boxed(callers));
        if (array && array->n_values)
        {
            peer = gst_value_get_structure(&array->values[0]);
        }
    }
    result.srt_statistics = gst_structure_get_double(peer, "rtt-ms", &result.rtt_ms);
    if (result.srt_statistics)
    {
        gint retransmissions = 0, lost = 0, dropped = 0;
        gst_structure_get_double(peer, "bandwidth-mbps", &result.bandwidth_mbps);
        gst_structure_get_uint64(peer, publishing ? "bytes-sent" : "bytes-received", &result.bytes);
        gst_structure_get_int(peer, "packets-retransmitted", &retransmissions);
        gst_structure_get_int(
            peer, publishing ? "packets-sent-lost" : "packets-received-lost", &lost);
        gst_structure_get_int(peer, "packets-sent-dropped", &dropped);
        result.retransmissions = std::max(0, retransmissions);
        result.lost = std::max(0, lost);
        result.dropped = std::max(0, dropped);
    }
    gst_structure_free(stats);
    return result;
}
} // namespace rkrobot
