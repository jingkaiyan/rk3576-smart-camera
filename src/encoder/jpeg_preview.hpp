#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rkrobot
{
class SharedVideoSource;

struct JpegFrame
{
    std::vector<unsigned char> bytes;
    std::uint64_t sequence{};
    std::chrono::steady_clock::time_point completed;
};

struct JpegPreviewState
{
    bool active{};
    std::uint64_t frames{};
    std::shared_ptr<const JpegFrame> latest;
    std::string error;
};

// One bounded, low-rate subscriber. No files and no independent device owner.
class JpegPreview
{
  public:
    JpegPreview();
    ~JpegPreview();
    void start(const std::shared_ptr<SharedVideoSource>& source, unsigned fps = 5);
    void stop();
    JpegPreviewState state() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
