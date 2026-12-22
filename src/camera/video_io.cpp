#include "video_io.hpp"
#include "buffer_audit.hpp"
#include "camera_capture.hpp"
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rkvision
{
namespace
{
std::string failure(const char* operation)
{
    return std::string(operation) + ": " + std::strerror(errno);
}

class LinuxVideoIo final : public VideoIo
{
  public:
    int open_device(const std::string& path) override
    {
        const int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
        {
            throw CameraError(failure("open video device"));
        }
        struct stat status = {};
        if (::fstat(fd, &status) < 0 || !S_ISCHR(status.st_mode))
        {
            ::close(fd);
            throw CameraError("video path must identify a character device");
        }
        return fd;
    }

    int make_wakeup() override
    {
        const int fd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (fd < 0)
        {
            throw CameraError(failure("eventfd"));
        }
        return fd;
    }

    int control(int fd, unsigned long request, void* argument) override
    {
        if (request == VIDIOC_QBUF)
        {
            const auto* buffer = static_cast<const v4l2_buffer*>(argument);
            rk_buffer_audit("QUEUE_BEGIN", fd, buffer->index);
        }
        if (request == VIDIOC_STREAMOFF)
        {
            rk_buffer_audit("OFF_BEGIN", fd);
        }
        int result;
        do
        {
            result = ::ioctl(fd, request, argument);
        } while (result < 0 && errno == EINTR);
        if (request == VIDIOC_QBUF || (request == VIDIOC_DQBUF && result == 0))
        {
            const auto* buffer = static_cast<const v4l2_buffer*>(argument);
            rk_buffer_audit(request == VIDIOC_QBUF ? "QUEUE_DONE" : "DEQUEUE",
                            fd,
                            buffer->index,
                            buffer->sequence,
                            buffer->flags,
                            0,
                            result);
        }
        if (request == VIDIOC_EXPBUF && result == 0)
        {
            const auto* buffer = static_cast<const v4l2_exportbuffer*>(argument);

            struct stat status
            {
            };

            if (::fstat(buffer->fd, &status) == 0)
            {
                rk_buffer_audit("EXPORT", fd, buffer->index, buffer->plane, status.st_ino);
            }
        }
        if (request == VIDIOC_STREAMOFF)
        {
            rk_buffer_audit("OFF_DONE", fd, 0, 0, 0, 0, result);
        }
        return result;
    }

    void* map(int fd, std::size_t length, unsigned long offset) override
    {
        return ::mmap(
            nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, static_cast<off_t>(offset));
    }

    void unmap(void* address, std::size_t length) noexcept override
    {
        ::munmap(address, length);
    }

    void close_fd(int fd) noexcept override
    {
        // A failed close must not be retried: the descriptor may already be reused.
        ::close(fd);
    }

    void wake(int fd) noexcept override
    {
        const std::uint64_t one = 1;
        ssize_t result;
        do
        {
            result = ::write(fd, &one, sizeof(one));
        } while (result < 0 && errno == EINTR);
    }

    WaitResult wait(int video_fd, int wake_fd, int timeout_ms) override
    {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;)
        {
            struct pollfd fds[2]{{video_fd, POLLIN, 0}, {wake_fd, POLLIN, 0}};
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       deadline - std::chrono::steady_clock::now())
                                       .count();
            const int result = ::poll(fds, 2, remaining > 0 ? static_cast<int>(remaining) : 0);
            if (result < 0 && errno == EINTR)
            {
                continue;
            }
            if (result < 0)
            {
                throw CameraError(failure("poll"));
            }
            if (result == 0)
            {
                return WaitResult::Timeout;
            }
            if (fds[1].revents & POLLIN)
            {
                return WaitResult::Cancelled;
            }
            if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL))
            {
                throw CameraError("capture cancellation descriptor failed");
            }
            if (fds[0].revents & (POLLHUP | POLLNVAL))
            {
                throw CameraError("video device disconnected or descriptor invalid");
            }
            if (fds[0].revents & POLLIN)
            {
                return WaitResult::Ready;
            }
            if (fds[0].revents & POLLERR)
            {
                throw CameraError("video device reported POLLERR");
            }
        }
    }
};
} // namespace

std::shared_ptr<VideoIo> linux_video_io()
{
    return std::make_shared<LinuxVideoIo>();
}
} // namespace rkvision
