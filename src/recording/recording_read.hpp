#pragma once
#include <sys/stat.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace rkrobot
{
// A pinned, read-only file capability. Only CatalogStore constructs one after
// matching the opened inode against the committed SQLite identity.
class RecordingFile
{
  public:
    RecordingFile(int descriptor, std::string artifact, const struct stat& identity);
    ~RecordingFile();
    RecordingFile(const RecordingFile&) = delete;
    RecordingFile& operator=(const RecordingFile&) = delete;
    int descriptor() const;
    bool unchanged() const;
    const std::string& artifact() const;

  private:
    int descriptor_;
    std::string artifact_;
    struct stat identity_;
};

struct RecordingOpenResult
{
    std::shared_ptr<RecordingFile> file;
    std::string error;
};

// One completion per request. Cancellation drops late results and their FDs;
// the catalog's existing bounded queue owns requests until the worker drains.
class RecordingOpenRequest
{
  public:
    void cancel();
    bool cancelled() const;
    std::optional<RecordingOpenResult> take();
    void complete(RecordingOpenResult result); // Catalog worker only.

  private:
    mutable std::mutex mutex_;
    bool cancelled_{false}, finished_{false};
    std::optional<RecordingOpenResult> result_;
};
} // namespace rkrobot
