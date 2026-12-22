// Opt-in LD_PRELOAD diagnostic. Arguments, return values and errno are preserved.
// No framebuffer mapping, DRM ownership, event reading or retry policy is added.
#include <xf86drmMode.h>
#include <dlfcn.h>
#include <unistd.h>
#include <atomic>
#include <array>
#include <chrono>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <string>

namespace
{
using Clock = std::chrono::steady_clock;
constexpr std::array<unsigned, 8> limits{1000, 4000, 8000, 16000, 25000, 50000, 100000, 250000};

struct Counters
{
    std::atomic<unsigned long long> calls{0}, failures{0}, total_us{0}, max_us{0};
    std::array<std::atomic<unsigned long long>, 9> histogram{};

    void add(int result, unsigned long long elapsed)
    {
        ++calls;
        if (result != 0)
        {
            ++failures;
        }
        total_us += elapsed;
        auto maximum = max_us.load();
        while (maximum < elapsed && !max_us.compare_exchange_weak(maximum, elapsed))
        {
        }
        std::size_t bucket = 0;
        while (bucket < limits.size() && elapsed >= limits[bucket])
        {
            ++bucket;
        }
        ++histogram[bucket];
    }
};

Counters plane, flip, atomic_sync, atomic_nonblock;

template <class Function, class... Args>
int invoke(Counters& counters, Function function, int previous_errno, Args... args)
{
    if (!function)
    {
        errno = ENOSYS;
        return -1;
    }
    const auto start = Clock::now();
    errno = previous_errno;
    const int result = function(args...);
    const int call_errno = errno;
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
    counters.add(result, static_cast<unsigned long long>(elapsed));
    errno = call_errno;
    return result;
}

void output(std::ostream& stream, const char* name, const Counters& c)
{
    stream << '"' << name << "\":{\"calls\":" << c.calls.load()
           << ",\"failures\":" << c.failures.load() << ",\"total_us\":" << c.total_us.load()
           << ",\"max_us\":" << c.max_us.load() << ",\"histogram\":[";
    for (std::size_t i = 0; i < c.histogram.size(); ++i)
    {
        if (i)
        {
            stream << ',';
        }
        stream << c.histogram[i].load();
    }
    stream << "]}";
}

__attribute__((destructor)) void save()
{
    const char* prefix = std::getenv("RKROBOT_DRM_TIMING_REPORT");
    if (!prefix || prefix[0] != '/'
        || !(plane.calls + flip.calls + atomic_sync.calls + atomic_nonblock.calls))
    {
        return;
    }
    const std::string path = std::string(prefix) + "." + std::to_string(getpid()) + ".json";
    std::ofstream stream(path);
    stream << "{\"pid\":" << getpid()
           << ",\"unit\":\"microseconds\",\"bucket_upper_exclusive_us\":[";
    for (std::size_t i = 0; i < limits.size(); ++i)
    {
        if (i)
        {
            stream << ',';
        }
        stream << limits[i];
    }
    stream << "],\"calls\":{";
    output(stream, "set_plane", plane);
    stream << ',';
    output(stream, "page_flip", flip);
    stream << ',';
    output(stream, "atomic_sync", atomic_sync);
    stream << ',';
    output(stream, "atomic_nonblock", atomic_nonblock);
    stream
        << "},\"scope\":\"DRM API call duration; not fence completion or end-to-end latency\"}\n";
}
} // namespace

extern "C" int drmModeSetPlane(int fd,
                               uint32_t plane_id,
                               uint32_t crtc_id,
                               uint32_t fb_id,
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
    const int previous = errno;
    static const auto function =
        reinterpret_cast<decltype(&drmModeSetPlane)>(dlsym(RTLD_NEXT, "drmModeSetPlane"));
    return invoke(
        plane, function, previous, fd, plane_id, crtc_id, fb_id, flags, x, y, w, h, sx, sy, sw, sh);
}

extern "C" int drmModePageFlip(int fd, uint32_t crtc_id, uint32_t fb_id, uint32_t flags, void* data)
{
    const int previous = errno;
    static const auto function =
        reinterpret_cast<decltype(&drmModePageFlip)>(dlsym(RTLD_NEXT, "drmModePageFlip"));
    return invoke(flip, function, previous, fd, crtc_id, fb_id, flags, data);
}

extern "C" int drmModeAtomicCommit(int fd, drmModeAtomicReqPtr request, uint32_t flags, void* data)
{
    const int previous = errno;
    static const auto function =
        reinterpret_cast<decltype(&drmModeAtomicCommit)>(dlsym(RTLD_NEXT, "drmModeAtomicCommit"));
    return invoke(flags & DRM_MODE_ATOMIC_NONBLOCK ? atomic_nonblock : atomic_sync,
                  function,
                  previous,
                  fd,
                  request,
                  flags,
                  data);
}
