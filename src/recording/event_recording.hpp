#pragma once
#include "event_clip_store.hpp"
#include <QJsonObject>
#include <cstdint>
#include <memory>
#include <string>

typedef struct _GstBuffer GstBuffer;

namespace rkrobot
{
struct Detection;
struct EventRecordingPolicy
{
    unsigned pre_seconds{5}, post_seconds{15}, max_seconds{60};
    bool record_person{true}, record_motion{true};
    bool fast_person_confirmation{false};
    unsigned keep_files{0};
    bool hevc{true}; // Fixed for the lifetime of this subscription.
    std::uint64_t ring_bytes{16ull * 1024 * 1024}, queue_bytes{32ull * 1024 * 1024};
    RecordingStoragePolicy storage{
        128ull * 1024 * 1024, 2ull * 1024 * 1024 * 1024, 64ull * 1024 * 1024};
};

// Encoder callbacks copy compressed bytes into bounded memory; all disk/mux I/O
// belongs to one worker. This class never retains a camera or MPP DMA-BUF.
class EventRecorder
{
  public:
    EventRecorder(std::string directory,
                  EventRecordingPolicy policy = {},
                  EventStoreHook hook = {});
    ~EventRecorder();
    EventRecorder(const EventRecorder&) = delete;
    EventRecorder& operator=(const EventRecorder&) = delete;
    void push(GstBuffer* encoded, std::uint64_t origin_ns) noexcept;
    void trigger(std::string key, std::string kind, std::uint64_t occurred_ns);
    void observe(bool person, bool motion, std::uint64_t input_ns, const Detection* strong_person = nullptr);
    QJsonObject snapshot() const;
    void refresh();
    void search(std::string kind, std::int64_t from_ms = 0, std::int64_t to_ms = 0);
    bool next_page();
    std::shared_ptr<RecordingOpenRequest> open(std::string artifact);
    void close();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
