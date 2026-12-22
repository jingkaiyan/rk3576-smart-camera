#include "nv12_file_layout.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>

namespace
{
class Device
{
  public:
    explicit Device(const char* path)
        : fd_(::open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC))
    {
        if (fd_ < 0)
        {
            throw std::runtime_error(std::string("Cannot open device: ") + std::strerror(errno));
        }
    }

    ~Device()
    {
        ::close(fd_);
    }

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    void query(unsigned long request, void* value)
    {
        int status;
        do
        {
            status = ::ioctl(fd_, request, value);
        } while (status < 0 && errno == EINTR);
        if (status < 0)
        {
            throw std::runtime_error(std::string("V4L2 read query failed: ")
                                     + std::strerror(errno));
        }
    }

  private:
    int fd_;
};
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc == 2 && std::string(argv[1]) == "--help")
        {
            std::cout
                << "v4l2_format_probe --device /dev/videoN\n"
                   "Read QUERYCAP/G_FMT only; writes a candidate NV12 file layout to stdout.\n"
                   "No capture, S_FMT, buffer allocation or inferred color conversion.\n"
                   "G_FMT is not frame-bound: verify capture bytesused/data_offset separately.\n";
            return 0;
        }
        if (argc != 3 || std::string(argv[1]) != "--device")
        {
            throw std::invalid_argument("Expected --device /dev/videoN; see --help");
        }
        Device device(argv[2]);
        v4l2_capability capability{};
        device.query(VIDIOC_QUERYCAP, &capability);
        const auto caps = capability.capabilities & V4L2_CAP_DEVICE_CAPS ? capability.device_caps
                                                                         : capability.capabilities;
        if (!(caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE))
        {
            throw std::invalid_argument("Device is not a multi-planar video capture endpoint");
        }
        v4l2_format format{};
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        device.query(VIDIOC_G_FMT, &format);
        rkrobot::write_nv12_file_layout(std::cout, rkrobot::nv12_file_layout(format));
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "v4l2_format_probe: " << error.what() << '\n';
        return 1;
    }
}
