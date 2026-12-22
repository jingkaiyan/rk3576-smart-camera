#pragma once
#include "recording_storage.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace rkrobot
{
// Explicit opt-in; no background or startup purge without a recording action.
struct RecordingRetentionPolicy
{
    bool enabled{false};
    unsigned keep_files{20};
    std::uint64_t max_age_seconds{7 * 24 * 60 * 60};
    RecordingStoragePolicy storage;
};

struct RecordingRetentionResult
{
    bool passed{false};
    std::string reason;
    std::vector<std::string> removed;
};

void validate_recording_retention(const RecordingRetentionPolicy& policy);
} // namespace rkrobot
