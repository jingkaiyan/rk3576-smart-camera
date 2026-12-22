#include <xf86drmMode.h>
#include <cerrno>

extern "C" int drmModeSetPlane(int fd,
                               uint32_t plane,
                               uint32_t crtc,
                               uint32_t fb,
                               uint32_t flags,
                               int32_t x,
                               int32_t y,
                               uint32_t w,
                               uint32_t h,
                               uint32_t sx,
                               uint32_t sy,
                               uint32_t sw,
                               uint32_t sh)
{
    errno = EBUSY;
    return fd == 7 && plane == 8 && crtc == 9 && fb == 10 && flags == 11 && x == -12 && y == 13
                   && w == 14 && h == 15 && sx == 16 && sy == 17 && sw == 18 && sh == 19
               ? -17
               : -99;
}

extern "C" int drmModePageFlip(int fd, uint32_t crtc, uint32_t fb, uint32_t flags, void* data)
{
    errno = EINTR;
    return fd == 1 && crtc == 2 && fb == 3 && flags == 4 && data == nullptr ? 0 : -99;
}

extern "C" int drmModeAtomicCommit(int fd, drmModeAtomicReqPtr request, uint32_t flags, void* data)
{
    errno = EINVAL;
    return fd == 20 && !request && !data && (flags == 0 || flags == DRM_MODE_ATOMIC_NONBLOCK) ? -31
                                                                                              : -99;
}
