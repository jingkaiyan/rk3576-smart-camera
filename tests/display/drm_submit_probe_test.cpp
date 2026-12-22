#include <xf86drmMode.h>
#include <cerrno>

int main()
{
    if (drmModeSetPlane(7, 8, 9, 10, 11, -12, 13, 14, 15, 16, 17, 18, 19) != -17 || errno != EBUSY)
    {
        return 1;
    }
    if (drmModePageFlip(1, 2, 3, 4, nullptr) != 0 || errno != EINTR)
    {
        return 1;
    }
    if (drmModeAtomicCommit(20, nullptr, 0, nullptr) != -31 || errno != EINVAL)
    {
        return 1;
    }
    if (drmModeAtomicCommit(20, nullptr, DRM_MODE_ATOMIC_NONBLOCK, nullptr) != -31
        || errno != EINVAL)
    {
        return 1;
    }
}
