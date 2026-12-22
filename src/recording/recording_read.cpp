#include "recording_read.hpp"
#include <unistd.h>

namespace rkrobot
{
RecordingFile::RecordingFile(int descriptor, std::string artifact, const struct stat& identity)
    : descriptor_(descriptor),
      artifact_(std::move(artifact)),
      identity_(identity)
{
}

RecordingFile::~RecordingFile()
{
    ::close(descriptor_);
}

int RecordingFile::descriptor() const
{
    return descriptor_;
}

const std::string& RecordingFile::artifact() const
{
    return artifact_;
}

bool RecordingFile::unchanged() const
{
    struct stat actual
    {
    };

    return ::fstat(descriptor_, &actual) == 0 && S_ISREG(actual.st_mode)
           && actual.st_dev == identity_.st_dev && actual.st_ino == identity_.st_ino
           && actual.st_size == identity_.st_size
           && actual.st_mtim.tv_sec == identity_.st_mtim.tv_sec
           && actual.st_mtim.tv_nsec == identity_.st_mtim.tv_nsec;
}

void RecordingOpenRequest::cancel()
{
    std::lock_guard<std::mutex> lock(mutex_);
    cancelled_ = true;
    result_.reset();
}

bool RecordingOpenRequest::cancelled() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return cancelled_;
}

std::optional<RecordingOpenResult> RecordingOpenRequest::take()
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto result = std::move(result_);
    result_.reset();
    return result;
}

void RecordingOpenRequest::complete(RecordingOpenResult result)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!cancelled_ && !finished_)
    {
        result_ = std::move(result);
    }
    finished_ = true;
}
} // namespace rkrobot
