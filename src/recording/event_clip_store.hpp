#pragma once
#include "recording_catalog_store.hpp"
#include "recording_storage.hpp"
#include <QJsonArray>
#include <QJsonObject>
#include <functional>
#include <memory>
#include <string>
#include <stdexcept>

typedef struct _GstElement GstElement;

namespace rkrobot
{
// C++ fault injection only; product code leaves this empty.
class EventRetentionFull : public std::runtime_error
{
  public:
    EventRetentionFull() : std::runtime_error("retention_no_space") {}
};

using EventStoreHook = std::function<void(const char* stage)>;

// Called only by the event writer. Reuses the recording catalog and quota guard.
class EventClipStore
{
  public:
    EventClipStore(std::string directory, RecordingStoragePolicy policy, EventStoreHook hook = {},
                   unsigned keep_files = 0);
    ~EventClipStore();
    void begin(const std::string& artifact);
    void attach(GstElement* sink);
    void commit(QJsonObject metadata);
    void abort();
    QJsonArray recent();
    QJsonObject inventory();
    QJsonObject search(const std::string& kind,
                       std::int64_t from_ms,
                       std::int64_t to_ms,
                       const std::string& after = {});
    std::shared_ptr<RecordingFile> open_committed(const std::string& artifact);
    unsigned recovered() const;
    int file() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
