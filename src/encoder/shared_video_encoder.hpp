#pragma once
#include <cstdint>
#include <memory>
#include <functional>
typedef struct _GstElement GstElement;
typedef struct _GstBuffer GstBuffer;

namespace rkrobot
{
class SharedVideoSource;

// Cumulative counters for this encoder lifetime. Snapshot fields can span neighboring frames.
struct SharedEncoderProgress
{
    struct Stage
    {
        std::uint64_t frames{}, timed_frames{}, total_age_us{};
    };

    Stage input, output;
};

// One hardware encoder; each consumer owns its muxer, timestamps and stop lifecycle.
class SharedVideoEncoder
{
  public:
    enum class Codec { Hevc };
    SharedVideoEncoder(std::shared_ptr<SharedVideoSource>, unsigned bitrate, unsigned gop,
                       Codec codec = Codec::Hevc);
    static Codec configured_codec();
    bool hevc() const { return codec_ == Codec::Hevc; }
    ~SharedVideoEncoder();
    SharedVideoEncoder(const SharedVideoEncoder&) = delete;
    SharedVideoEncoder& operator=(const SharedVideoEncoder&) = delete;
    // attach/check belong to one control thread; dispatch runs on the encoder thread.
    void attach(GstElement* pipeline);
    // Scoped observer; callback must only enqueue bounded memory, never perform I/O.
    std::shared_ptr<void> observe(std::function<void(GstBuffer*, std::uint64_t)> callback);
    void set_demand(bool enabled);
    void check(bool live_reader_waiting = false);
    SharedEncoderProgress progress() const;
    bool owns(const std::shared_ptr<SharedVideoSource>& source) const;
    unsigned bitrate() const;
    unsigned gop() const;
    // Only an exclusively used publishing encoder may adapt its target bitrate.
    void set_bitrate(unsigned bitrate, GstElement* idle_loopback = nullptr);

  private:
    const Codec codec_;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
