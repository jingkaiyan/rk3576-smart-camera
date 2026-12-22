#pragma once
#include <gst/gst.h>

namespace rkrobot
{
// Closed, versioned provenance; ordinary appsrc and disk errors must not match it.
inline GstStructure* encoded_consumer_limit_details()
{
    return gst_structure_new("rk-shared-h265-queue-limit", "version", G_TYPE_UINT, 1u, nullptr);
}

inline bool is_consumer_limit(GstMessage* message, const char* name)
{
    if (!message || GST_MESSAGE_TYPE(message) != GST_MESSAGE_ERROR)
    {
        return false;
    }
    auto* source = GST_MESSAGE_SRC(message);
    if (!source || !GST_IS_ELEMENT(source))
    {
        return false;
    }
    auto* factory = gst_element_get_factory(GST_ELEMENT(source));
    if (!factory
        || !g_str_equal(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "appsrc"))
    {
        return false;
    }
    const GstStructure* details = nullptr;
    gst_message_parse_error_details(message, &details);
    guint version = 0;
    if (!details || !gst_structure_has_name(details, name)
        || !gst_structure_get_uint(details, "version", &version) || version != 1)
    {
        return false;
    }
    GError* error = nullptr;
    gst_message_parse_error(message, &error, nullptr);
    const bool matches = error && error->domain == GST_RESOURCE_ERROR
                         && error->code == GST_RESOURCE_ERROR_NO_SPACE_LEFT;
    g_clear_error(&error);
    return matches;
}

inline bool is_encoded_consumer_limit(GstMessage* message)
{
    return is_consumer_limit(message, "rk-shared-h265-queue-limit");
}

inline GstStructure* pcm_consumer_limit_details()
{
    return gst_structure_new("rk-shared-pcm-queue-limit", "version", G_TYPE_UINT, 1u, nullptr);
}

inline bool is_pcm_consumer_limit(GstMessage* message)
{
    return is_consumer_limit(message, "rk-shared-pcm-queue-limit");
}

inline GstStructure* raw_consumer_limit_details()
{
    return gst_structure_new("rk-shared-raw-queue-limit", "version", G_TYPE_UINT, 1u, nullptr);
}

inline bool is_raw_consumer_limit(GstMessage* message)
{
    return is_consumer_limit(message, "rk-shared-raw-queue-limit");
}
} // namespace rkrobot