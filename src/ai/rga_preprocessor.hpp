#pragma once
#include <cstddef>
#include <memory>

namespace rkrobot
{
struct Nv12FrameView
{
    const unsigned char* y{};
    const unsigned char* uv{};
    int width{}, height{}, y_stride{}, uv_stride{};
    bool bt709{true};
    bool full_range{false};
};

// Reused staging/RGB buffers. NV12 plane packing is a CPU copy; resize and CSC
// run on RGA. This interface deliberately does not claim end-to-end zero-copy.
class RgaPreprocessor
{
  public:
    explicit RgaPreprocessor(int output_size = 640);
    ~RgaPreprocessor();
    RgaPreprocessor(const RgaPreprocessor&) = delete;
    RgaPreprocessor& operator=(const RgaPreprocessor&) = delete;
    const unsigned char* convert(const Nv12FrameView& frame);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
