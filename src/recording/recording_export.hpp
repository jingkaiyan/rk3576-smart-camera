#pragma once
#include "recording_read.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace rkrobot
{
struct RecordingExportPolicy
{
    std::uint64_t reserve_bytes{16u * 1024 * 1024};
    std::uint64_t max_bytes{4ull * 1024 * 1024 * 1024};
    bool prefer_anonymous{true};
};

struct RecordingExportSnapshot
{
    std::string phase{"Idle"}, reason, artifact, directory, target, sha256, staging, partial;
    std::uint64_t size{}, copied{}, verified{};
    bool active{false}, published{false}, partial_retained{false};
};
enum class RecordingExportStep
{
    ChunkCopied,
    BeforeVerify,
    BeforePublish,
    Published
};

// One control owner, one worker, one task. Storage I/O never runs on the GUI or
// catalog thread. Hooks are only for deterministic native failure/cancel tests.
class RecordingExporter
{
  public:
    using Hook = std::function<void(RecordingExportStep, int, const std::string&)>;
    explicit RecordingExporter(RecordingExportPolicy policy = {}, Hook hook = {});
    ~RecordingExporter();
    RecordingExporter(const RecordingExporter&) = delete;
    RecordingExporter& operator=(const RecordingExporter&) = delete;
    bool start(std::shared_ptr<RecordingFile> source, std::string directory);
    void cancel();
    RecordingExportSnapshot snapshot() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
