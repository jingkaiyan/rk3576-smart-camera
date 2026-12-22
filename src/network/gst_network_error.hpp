#pragma once
#include <gst/gst.h>
#include <cstdint>
#include <cstring>

namespace rkrobot
{
inline bool retryable_network_input_error(GQuark domain,
                                          int code,
                                          const char* factory,
                                          std::uint64_t decoded_video)
{
    if (!factory)
    {
        return false;
    }
    if (domain == GST_RESOURCE_ERROR)
    {
        return std::strcmp(factory, "srtsrc") == 0;
    }
    // A replacement connection may begin with the tail of the old GOP and end
    // before a decodable frame. Retry within the owner's existing outage budget.
    return decoded_video == 0 && domain == GST_STREAM_ERROR
           && (code == GST_STREAM_ERROR_DECODE || code == GST_STREAM_ERROR_WRONG_TYPE)
           && std::strcmp(factory, "h265parse") == 0;
}
} // namespace rkrobot
