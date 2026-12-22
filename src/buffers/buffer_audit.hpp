#pragma once
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <time.h>

// Opt-in metadata trace. Never maps pixels or changes buffer ownership.
inline void rk_buffer_audit(const char* event,
                            int fd,
                            std::uint64_t a = 0,
                            std::uint64_t b = 0,
                            std::uint64_t c = 0,
                            std::uint64_t d = 0,
                            int result = 0) noexcept
{
    static const bool enabled = []
    {
        const auto* value = std::getenv("RKROBOT_BUFFER_AUDIT");
        return value && std::strcmp(value, "1") == 0;
    }();
    if (!enabled)
    {
        return;
    }
    const int saved_errno = errno;
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    std::fprintf(stderr,
                 "RKBUF %llu %s %d %llu %llu %llu %llu %d\n",
                 static_cast<unsigned long long>(now.tv_sec) * 1000000000ULL + now.tv_nsec,
                 event,
                 fd,
                 static_cast<unsigned long long>(a),
                 static_cast<unsigned long long>(b),
                 static_cast<unsigned long long>(c),
                 static_cast<unsigned long long>(d),
                 result);
    errno = saved_errno;
}
