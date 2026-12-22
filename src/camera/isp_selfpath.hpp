#pragma once
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <stdexcept>
#include <string>
namespace rkrobot {
// Only enabled by an exclusive session. A previous 1080p session can leave
// a top-left crop in rkisp even when the sensor is back at 3840x2160.
inline void prepare_selfpath(const std::string& node, unsigned width = 3840)
{
    if (node.compare(0, 10, "/dev/video") || node.size() <= 10
        || node.find_first_not_of("0123456789", 10) != std::string::npos)
        throw std::invalid_argument("Invalid AI video device");
    const int fd = open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        throw std::runtime_error("AI selfpath unavailable");
    v4l2_capability cap{};
    v4l2_selection sel{};
    sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    sel.target = V4L2_SEL_TGT_CROP_BOUNDS;
    const auto full = [&] {
        return !sel.r.left && !sel.r.top && (width == 3840 || width == 1920)
               && sel.r.width == width && sel.r.height == width * 9 / 16;
    };
    const bool queried = ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0;
    const std::string card(reinterpret_cast<const char*>(cap.card));
    const std::string bus(reinterpret_cast<const char*>(cap.bus_info));
    // The VPSS link must already be streaming before the main path starts.
    const bool match = queried && card == "rkisp_selfpath" && bus == "platform:rkisp-vir2"
                       && ioctl(fd, VIDIOC_G_SELECTION, &sel) == 0 && full();
    sel.target = V4L2_SEL_TGT_CROP;
    const bool valid = match && ioctl(fd, VIDIOC_S_SELECTION, &sel) == 0
                       && ioctl(fd, VIDIOC_G_SELECTION, &sel) == 0 && full();
    close(fd);
    if (!valid)
        throw std::runtime_error("AI auxiliary path must cover the entire sensor crop");
}

}
