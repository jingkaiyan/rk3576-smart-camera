#pragma once
#include "video_io.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace rkvision
{
namespace detail
{
struct State;
struct Lease;
} // namespace detail

class CameraError : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

class CaptureTimeout : public CameraError
{
  public:
    using CameraError::CameraError;
};

class CaptureCancelled : public CameraError
{
  public:
    using CameraError::CameraError;
};
enum class BufferApi
{
    Auto,
    SinglePlanar,
    MultiPlanar
};

struct Format
{
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fourcc = 0;
    std::uint32_t field = 0;
    std::uint32_t colorspace = 0;
    std::uint32_t ycbcr_encoding = 0;
    std::uint32_t quantization = 0;
    std::uint32_t transfer_function = 0;
    std::vector<std::uint32_t> strides;
    std::vector<std::uint32_t> image_sizes;
};

struct DeviceInfo
{
    std::string path;
    std::string driver;
    std::string card;
    std::string bus;
    std::uint32_t capabilities = 0;
    BufferApi api = BufferApi::Auto;
    Format current;
    std::vector<std::uint32_t> formats;
};

struct CaptureColorMetadata
{
    std::uint32_t colorspace{};
    std::uint32_t transfer_function{};
    std::uint32_t ycbcr_encoding{};
    std::uint32_t quantization{};
};

inline constexpr std::uint32_t kMaxCaptureBuffers = 12;

struct CaptureConfig
{
    std::string device;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fourcc = 0;
    std::uint32_t buffers = 4;
    BufferApi api = BufferApi::Auto;
    std::optional<CaptureColorMetadata> color_metadata; // Explicit negotiation, not an ISP change.
    bool export_dmabuf = false; // Required EXPBUF support when true; no silent fallback.
    bool read_only_consumers = false; // Export read-only; consumers must not write through device imports.
    bool map_cpu = true;        // False requires export_dmabuf; PlaneView::data remains null.
};

struct PlaneView
{
    const std::byte* data = nullptr;
    std::size_t bytes = 0;       // Valid payload, excluding data_offset.
    std::size_t mapped_size = 0; // Zero when CPU mapping was not requested.
    std::uint32_t data_offset = 0;
    std::uint32_t stride = 0;
    int dma_fd = -1; // Borrowed. Valid only while this frame lease is retained.
};

struct FrameInfo
{
    std::uint64_t generation = 0;
    std::uint32_t sequence = 0;
    std::uint32_t buffer_index = 0;
    std::int64_t timestamp_us = 0;
    std::uint32_t flags = 0; // Preserve V4L2 timestamp/source/error flags.
};

// Move-only, synchronous MMAP lease. Its views expire when this object dies.
// Do not submit a view to asynchronous hardware without retaining its lease.
class Frame
{
  public:
    ~Frame();
    Frame(Frame&&) noexcept;
    Frame& operator=(Frame&&) noexcept;
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
    const FrameInfo& info() const;
    const std::vector<PlaneView>& planes() const;

  private:
    friend class CameraSession;
    explicit Frame(std::unique_ptr<detail::Lease> lease);
    std::unique_ptr<detail::Lease> lease_;
};

struct CapturePoolStats
{
    std::uint32_t buffers{}, leased{}, peak_leased{};
};

class CameraSession
{
  public:
    static std::unique_ptr<CameraSession> start(const CaptureConfig& config,
                                                std::shared_ptr<VideoIo> io = linux_video_io());
    ~CameraSession();
    CameraSession(const CameraSession&) = delete;
    CameraSession& operator=(const CameraSession&) = delete;
    Frame next(int timeout_ms);
    // May run concurrently with next(); wakes its poll. Retained frames keep
    // their mappings alive after stop. Exactly one next() consumer is supported.
    void stop();
    const DeviceInfo& device() const;
    std::uint32_t buffer_count() const;
    CapturePoolStats pool_stats() const;

  private:
    explicit CameraSession(std::shared_ptr<detail::State> state);
    std::shared_ptr<detail::State> state_;
};

DeviceInfo inspect_device(const std::string& path,
                          BufferApi api = BufferApi::Auto,
                          std::shared_ptr<VideoIo> io = linux_video_io());
std::uint32_t parse_fourcc(const std::string& value);
std::string fourcc_string(std::uint32_t value);
} // namespace rkvision
