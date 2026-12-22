#pragma once
#include "media_control.hpp"
#include "recording_retention.hpp"
typedef struct _GstElement GstElement;
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rkrobot
{
struct RecordingSegmentSummary
{
    std::string artifact;
    std::uint64_t bytes{}, start_pts{}, end_pts{};
};

struct RecordingSegmentsSnapshot
{
    unsigned completed{}, removed{};
    std::string error;
    std::vector<RecordingSegmentSummary> recent;
};

// Synchronous splitmux output: previous sink is NULL before format-location.
// Only the serialized sink callback performs switching; observer reads are locked.
class RecordingSegments
{
  public:
    using Maintenance = std::function<RecordingRetentionResult(bool, const std::string&)>;
    RecordingSegments(int directory,
                      Operation operation,
                      RecordingStoragePolicy policy,
                      Maintenance maintenance);
    ~RecordingSegments();
    void attach(GstElement* splitmux, GstElement* sink);
    RecordingStorageFailure check_write(std::uint64_t bytes);
    void finish(bool complete, std::uint64_t end_pts = 0);
    RecordingSegmentsSnapshot snapshot() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
