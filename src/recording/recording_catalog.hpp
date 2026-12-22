#pragma once
#include "recording_retention.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rkrobot
{
class RecordingOpenRequest;

struct RecordingCatalogEntry
{
    std::string artifact, status;
    std::uint64_t bytes{};
    std::int64_t saved_ms{};
};

struct RecordingCatalogSnapshot
{
    std::string phase{"Starting"};
    std::string latest_artifact, last_indexed_artifact, error;
    std::uint64_t ready{}, missing{}, changed{}, orphan{}, partial{}, unsafe{};
    std::uint64_t pending{}, errors{}, dropped{}, revision{};
    bool scan_truncated{false};
    // Current page of indexed entries, including missing/changed identities. This is a
    // bounded metadata view, not a playback authorization or a media probe.
    std::vector<RecordingCatalogEntry> recent;
    std::string page_after, next_page_after;
    unsigned page_number{1};
    bool worker_available{true};
    std::string delete_phase{"Idle"}, delete_artifact, delete_reason;
    std::uint64_t deleted{}, pending_deletions{}, recovered_deletions{};
    std::vector<std::string> recovered_delete_artifacts;
    bool page_reset{false};
};

// One worker owns SQLite and filesystem checks. No producer performs storage I/O.
// One catalog owns a directory at a time; close is called by the control owner.
// Index only after the recorder confirms durable publication; never promote orphans
// or partials automatically, and never delete media during reconciliation.
class RecordingCatalog
{
  public:
    explicit RecordingCatalog(std::string private_directory);
    ~RecordingCatalog();
    RecordingCatalog(const RecordingCatalog&) = delete;
    RecordingCatalog& operator=(const RecordingCatalog&) = delete;
    bool index_committed(std::string artifact);
    bool refresh();
    // Control-owner navigation is single-flight; busy and page boundaries are
    // harmless false returns. Refresh/indexing retain the historical page anchor.
    bool next_page();
    bool previous_page();
    bool first_page();
    std::shared_ptr<RecordingOpenRequest> open_committed(std::string artifact);
    bool remove_committed(std::string artifact);
    // Recorder-worker-only blocking rendezvous. SQL/erase remains catalog-worker-owned.
    RecordingRetentionResult
    maintain(const RecordingRetentionPolicy& policy, bool reserve_next, std::string committed = {});
    RecordingCatalogSnapshot snapshot() const;
    void close();

    static constexpr unsigned queue_limit = 16;
    static constexpr unsigned entry_limit = 4096;
    static constexpr unsigned recent_limit = 20;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
