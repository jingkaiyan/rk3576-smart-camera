// Rockchip IMX415 enum_frame_interval reports hdr_mode in reserved[0].
#include <linux/v4l2-subdev.h>
#include <linux/rk-camera-module.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>

int main(int argc, char** argv)
{
    const bool active_only = argc == 3 && std::strcmp(argv[2], "--active") == 0;
    if (argc != 2 && !active_only)
    {
        std::fprintf(stderr, "Usage: imx415_modes /dev/v4l-subdevN [--active]\n");
        return 2;
    }
    const int fd = open(argv[1], O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        std::perror("open subdevice");
        return 1;
    }
    if (active_only)
    {
        rkmodule_hdr_cfg hdr{};
        v4l2_subdev_frame_interval interval{};
        if (ioctl(fd, RKMODULE_GET_HDR_CFG, &hdr) < 0
            || ioctl(fd, VIDIOC_SUBDEV_G_FRAME_INTERVAL, &interval) < 0)
        {
            std::perror("read active IMX415 mode");
            close(fd);
            return 1;
        }
        std::printf("hdr=%u fps=%u/%u\n", hdr.hdr_mode,
                    interval.interval.denominator, interval.interval.numerator);
        const unsigned streams = hdr.hdr_mode == 5 ? 2 : hdr.hdr_mode == 6 ? 3 : 1;
        for (unsigned index = 0; index < streams; ++index)
        {
            rkmodule_channel_info channel{};
            channel.index = index;
            if (ioctl(fd, RKMODULE_GET_CHANNEL_INFO, &channel) < 0)
            {
                std::perror("read active IMX415 channel");
                close(fd);
                return 1;
            }
            std::printf("channel=%u vc=%u width=%u height=%u mbus=0x%x\n",
                        index, channel.vc, channel.width, channel.height, channel.bus_fmt);
        }
        close(fd);
        return 0;
    }
    for (unsigned index = 0; ; ++index)
    {
        v4l2_subdev_frame_interval_enum mode{};
        mode.index = index;
        mode.which = V4L2_SUBDEV_FORMAT_ACTIVE;
        if (ioctl(fd, VIDIOC_SUBDEV_ENUM_FRAME_INTERVAL, &mode) < 0)
        {
            if (index && errno == EINVAL)
                break;
            std::perror("enum IMX415 mode");
            close(fd);
            return 1;
        }
        const auto hdr = mode.reserved[0];
        const char* label = "unknown";
        switch (hdr)
        {
            case 0: label = "linear"; break;
            case 5: label = "HDR2"; break;
            case 6: label = "HDR3"; break;
        }
        std::printf("%u %ux%u mbus=0x%x fps=%u/%u mode=%s(%u)\n", index,
                    mode.width, mode.height, mode.code, mode.interval.denominator,
                    mode.interval.numerator, label, hdr);
    }
    close(fd);
    return 0;
}
