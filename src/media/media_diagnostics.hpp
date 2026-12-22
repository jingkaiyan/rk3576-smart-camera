#pragma once
#include "network_rate.hpp"
#include <string>
#include <chrono>
#include <optional>

typedef struct _GstMessage GstMessage;
typedef struct _GstElement GstElement;

namespace rkrobot
{
enum class MediaFailureReason
{
    None,
    EncodedConsumerQueueLimit,
    PcmConsumerQueueLimit,
    RawConsumerQueueLimit
};

struct MediaDiagnostic
{
    std::string factory;
    std::string domain;
    int code{0};
    MediaFailureReason reason{MediaFailureReason::None};
};

// Never returns message text, debug strings, object names or endpoint properties.
MediaDiagnostic media_diagnostic(GstMessage* message);
StreamNetworkSnapshot observe_stream_network(GstElement* pipeline, bool publishing);

// Bounded queues legitimately touch their limit during an encoded-keyframe burst.
// A single control owner reports failure only after 500 ms continuously at a limit.
// The actual buffer/byte/time caps and media-progress deadlines remain unchanged.
class NetworkQueueWatchdog
{
  public:
    using Time = std::chrono::steady_clock::time_point;
    bool congested(bool at_limit, Time now);

  private:
    std::optional<Time> full_since_;
};
} // namespace rkrobot
