#pragma once
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace rkrobot::threads {
enum class Role { Ui, Render, Capture, Perception, Npu, Codec, Snapshot, Storage, Network, Monitor };
struct Policy { const char* name; unsigned mask; int nice; };
inline Policy policy(Role role)
{
    switch (role) {
    case Role::Ui: return {"ui", 0xf0, 0};
    case Role::Render: return {"render", 0xf0, -1};
    case Role::Capture: return {"capture", 0xf0, -2};
    case Role::Perception: return {"perception", 0x0f, 0};
    case Role::Npu: return {"npu-worker", 0x0f, 0};
    case Role::Codec: return {"codec-submit", 0x0f, 0};
    case Role::Snapshot: return {"snapshot", 0x0f, 5};
    case Role::Storage: return {"storage", 0x0f, 5};
    case Role::Network: return {"network", 0x0f, 2};
    case Role::Monitor: return {"monitor", 0x0f, 10};
    }
    return {"invalid", 0, 0};
}
inline thread_local Role current_role = Role::Ui;
inline thread_local bool configured = false;
inline bool apply(Role role, bool announce = true) noexcept
{
    const char* enabled = std::getenv("RKROBOT_CLUSTER_POLICY");
    if (!enabled || enabled[0] != '1') return true;
    if (configured && current_role == role) return true;
    const auto p = policy(role);
    cpu_set_t cpus; CPU_ZERO(&cpus);
    for (unsigned cpu = 0; cpu < 8; ++cpu)
        if (p.mask & (1u << cpu)) CPU_SET(cpu, &cpus);
    const auto tid = static_cast<pid_t>(syscall(SYS_gettid));
    const int affinity_error = pthread_setaffinity_np(pthread_self(), sizeof cpus, &cpus);
    const int nice_error = setpriority(PRIO_PROCESS, tid, p.nice) == 0 ? 0 : errno;
    if (announce || affinity_error || nice_error)
        std::fprintf(stderr, "thread_policy tid=%d role=%s mask=0x%02x nice=%d affinity_error=%d nice_error=%d\n",
                     tid, p.name, p.mask, p.nice, affinity_error, nice_error);
    configured = affinity_error == 0 && nice_error == 0;
    current_role = role;
    return configured;
}
} // namespace rkrobot::threads
