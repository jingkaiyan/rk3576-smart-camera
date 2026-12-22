#include "buffer_audit.hpp"
#include <dlfcn.h>
#include <sys/stat.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

// Trace public libdrm entrypoints: distro libdrm binds drmIoctl internally.
// This library is only loaded by the bounded diagnostic application.
template <typename Function> Function next(const char* name)
{
    return reinterpret_cast<Function>(dlsym(RTLD_NEXT, name));
}

extern "C" int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t* handle)
{
    static auto real = next<decltype(&drmPrimeFDToHandle)>("drmPrimeFDToHandle");
    if (!real) { errno = ENOSYS; return -1; }
    const int result = real(fd, prime_fd, handle);
    const int saved = errno;
    struct stat status{};
    if (result == 0 && fstat(prime_fd, &status) == 0)
        rk_buffer_audit("IMPORT", fd, *handle, status.st_ino);
    errno = saved;
    return result;
}

extern "C" int drmModeAddFB2(int fd, uint32_t width, uint32_t height, uint32_t format,
    const uint32_t handles[4], const uint32_t pitches[4], const uint32_t offsets[4],
    uint32_t* fb, uint32_t flags)
{
    static auto real = next<decltype(&drmModeAddFB2)>("drmModeAddFB2");
    if (!real) { errno = ENOSYS; return -1; }
    const int result = real(fd, width, height, format, handles, pitches, offsets, fb, flags);
    if (result == 0)
        rk_buffer_audit("FRAMEBUFFER", fd, *fb, handles[0], format);
    return result;
}

extern "C" int drmModeAddFB2WithModifiers(int fd, uint32_t width, uint32_t height,
    uint32_t format, const uint32_t handles[4], const uint32_t pitches[4],
    const uint32_t offsets[4], const uint64_t modifiers[4], uint32_t* fb, uint32_t flags)
{
    static auto real = next<decltype(&drmModeAddFB2WithModifiers)>("drmModeAddFB2WithModifiers");
    if (!real) { errno = ENOSYS; return -1; }
    const int result = real(fd, width, height, format, handles, pitches, offsets, modifiers, fb, flags);
    if (result == 0)
        rk_buffer_audit("FRAMEBUFFER", fd, *fb, handles[0], format);
    return result;
}

extern "C" int drmModeSetPlane(int fd, uint32_t plane, uint32_t crtc, uint32_t fb,
    uint32_t flags, int32_t x, int32_t y, uint32_t w, uint32_t h,
    uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh)
{
    static auto real = next<decltype(&drmModeSetPlane)>("drmModeSetPlane");
    if (!real) { errno = ENOSYS; return -1; }
    rk_buffer_audit("PLANE_BEGIN", fd, plane, fb, crtc);
    const char* inject = std::getenv("RKROBOT_AUDIT_FAIL_DISABLE");
    if (fb == 0 && inject && std::strcmp(inject, "1") == 0)
    {
        errno = EBUSY;
        rk_buffer_audit("PLANE_DONE", fd, plane, fb, crtc, 0, -1);
        return -1;
    }
    const int result = real(fd, plane, crtc, fb, flags, x, y, w, h, sx, sy, sw, sh);
    rk_buffer_audit("PLANE_DONE", fd, plane, fb, crtc, 0, result);
    return result;
}
