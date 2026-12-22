#pragma once
#include <cstddef>
#include <memory>
#include <string>

namespace rkvision
{
enum class WaitResult
{
    Ready,
    Timeout,
    Cancelled
};

// Kernel boundary, injectable for lifecycle tests without a real sensor.
class VideoIo
{
  public:
    virtual ~VideoIo() = default;
    virtual int open_device(const std::string& path) = 0;
    virtual int make_wakeup() = 0;
    virtual int control(int fd, unsigned long request, void* argument) = 0;
    virtual void* map(int fd, std::size_t length, unsigned long offset) = 0;
    virtual void unmap(void* address, std::size_t length) noexcept = 0;
    virtual void close_fd(int fd) noexcept = 0;
    virtual void wake(int fd) noexcept = 0;
    virtual WaitResult wait(int video_fd, int wake_fd, int timeout_ms) = 0;
};

std::shared_ptr<VideoIo> linux_video_io();
} // namespace rkvision
