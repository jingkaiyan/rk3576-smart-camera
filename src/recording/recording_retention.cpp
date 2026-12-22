#include "recording_retention.hpp"
#include <stdexcept>

namespace rkrobot
{
void validate_recording_retention(const RecordingRetentionPolicy& policy)
{
    validate_recording_storage(policy.storage);
    if (policy.keep_files < 2 || policy.keep_files > 1000
        || policy.max_age_seconds > 365ull * 24 * 60 * 60)
    {
        throw std::invalid_argument("Retention requires 2..1000 files and age <=365 days");
    }
}
} // namespace rkrobot
