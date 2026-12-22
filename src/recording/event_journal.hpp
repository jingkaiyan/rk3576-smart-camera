#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rkrobot
{
struct JournalEvent
{
    std::string kind, detail, artifact;
    std::uint64_t entry{};
    std::int64_t utc_ms{};
};

struct JournalSnapshot
{
    std::string phase{"Starting"};
    std::uint64_t written{}, dropped{}, errors{}, queued{}, retained{};
    std::vector<JournalEvent> recent;
};

// One worker owns SQLite. Producers only enqueue bounded metadata, never file I/O.
class EventJournal
{
  public:
    EventJournal(std::string path, std::string session);
    ~EventJournal();
    EventJournal(const EventJournal&) = delete;
    EventJournal& operator=(const EventJournal&) = delete;
    bool append(JournalEvent event);
    JournalSnapshot snapshot() const;
    void close();

    static constexpr unsigned queue_limit = 64;
    static constexpr unsigned record_limit = 1000;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
