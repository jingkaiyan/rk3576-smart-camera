#pragma once
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct sqlite3;

namespace rkrobot::detail
{
struct RecordingDeleteResult
{
    std::string phase, reason;
};

struct RecordingDeleteRecovery
{
    std::set<std::string> pending;
    std::vector<std::string> completed;
};
enum class RecordingDeleteStep
{
    IntentCommitted,
    SourceVerified,
    Quarantined,
    Unlinked
};

// Worker-only durable deletion journal. Borrowed DB and directory are protected
// by the catalog's exclusive owner. Hooks are solely for deterministic crash tests.
class RecordingDeletion
{
  public:
    using Hook = std::function<void(RecordingDeleteStep)>;
    RecordingDeletion(int directory, sqlite3* database, Hook hook = {});
    RecordingDeleteResult erase(const std::string& artifact);
    RecordingDeleteRecovery recover();
    std::set<std::string> pending() const;

  private:
    int directory_;
    sqlite3* database_;
    Hook hook_;
    RecordingDeleteResult resume(const std::string& artifact);
    void checkpoint(RecordingDeleteStep step);
};
} // namespace rkrobot::detail
