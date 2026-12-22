#pragma once
#include "recording_catalog.hpp"
#include "recording_read.hpp"
#include "recording_delete.hpp"
#include <memory>
#include <string>

namespace rkrobot::detail
{
bool valid_artifact_name(const std::string& name);

// Worker-only SQLite and filesystem operations; no queue or Qt dependencies.
class CatalogStore
{
  public:
    explicit CatalogStore(const std::string& directory);
    ~CatalogStore();
    CatalogStore(const CatalogStore&) = delete;
    CatalogStore& operator=(const CatalogStore&) = delete;
    void set_protected(const std::string& name, bool protect);
    void index(const std::string& artifact);
    std::shared_ptr<RecordingFile> open(const std::string& artifact);
    RecordingDeleteResult erase(const std::string& artifact);
    RecordingRetentionResult maintain(const RecordingRetentionPolicy& policy,
                                      bool reserve_next,
                                      const std::string& committed);
    RecordingCatalogSnapshot reconcile(const std::string& after = {});

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot::detail
