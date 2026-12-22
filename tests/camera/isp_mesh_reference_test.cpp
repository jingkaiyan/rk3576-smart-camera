// Run with camera capture and rkaiq stopped. Exercises the vendor mesh FD ABI.
#include <linux/videodev2.h>
// Vendor UAPI uses BIT_ULL without defining it for userspace.
#define BIT_ULL(index) (1ULL << (index))
#include <linux/rk-isp39-config.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace
{
void check(bool success, const char* operation)
{
    if (!success)
        throw std::runtime_error(std::string(operation) + ": " + std::strerror(errno));
}

void exercise(int parameters, unsigned long long module)
{
    rkisp_meshbuf_size size{};
    size.module_id = module;
    size.meas_width = 1920;
    size.meas_height = 1080;
    size.buf_cnt = ISP39_MESH_BUF_NUM;
    for (unsigned round = 0; round < 64; ++round)
    {
        check(ioctl(parameters, RKISP_CMD_SET_MESHBUF_SIZE, &size) == 0, "allocate/re-export mesh");
        rkisp_meshbuf_info info{};
        info.module_id = module;
        check(ioctl(parameters, RKISP_CMD_GET_MESHBUF_INFO, &info) == 0, "get mesh FDs");
        for (unsigned index = 0; index < ISP39_MESH_BUF_NUM; ++index)
        {
            const int fd = info.buf_fd[index];
            check(fd >= 0 && info.buf_size[index] > 0, "valid mesh FD");
            void* mapping = mmap(nullptr, info.buf_size[index], PROT_READ, MAP_SHARED, fd, 0);
            check(mapping != MAP_FAILED, "map mesh");
            check(munmap(mapping, info.buf_size[index]) == 0, "unmap mesh");
            check(close(fd) == 0, "close exported FD");
        }
        // Keep the driver's allocation for the next export. This is the path
        // that used to transfer the driver's last reference into a user FD.
    }
    check(ioctl(parameters, RKISP_CMD_MESHBUF_FREE, &module) == 0, "free driver's mesh");
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr << "Usage: isp_mesh_reference_test /dev/v4l-subdevN\n";
        return 2;
    }
    const int parameters = open(argv[1], O_RDWR | O_CLOEXEC);
    if (parameters < 0)
    {
        std::cerr << "Cannot open ISP subdevice\n";
        return 1;
    }
    try
    {
        exercise(parameters, ISP39_MODULE_CAC);
        exercise(parameters, ISP39_MODULE_LDCH);
        exercise(parameters, ISP39_MODULE_LDCV);
        check(close(parameters) == 0, "close ISP parameters");
        std::cout << "PASS: 3 modules x 64 exports x 2 FDs; map/close/free completed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        close(parameters);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
