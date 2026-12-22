#include "thread_policy.hpp"
#include <cassert>
#include <cstring>
#include <thread>

using namespace rkrobot::threads;
void verify(Role role)
{
    assert(apply(role));
    cpu_set_t actual; CPU_ZERO(&actual);
    assert(pthread_getaffinity_np(pthread_self(), sizeof actual, &actual) == 0);
    const auto expected = policy(role);
    for (unsigned cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        assert(bool(CPU_ISSET(cpu, &actual)) == bool(cpu < 8 && (expected.mask & (1u << cpu))));
    assert(getpriority(PRIO_PROCESS, syscall(SYS_gettid)) == expected.nice);
}
int main(int argc, char** argv)
{
    for (Role role : {Role::Ui, Role::Render, Role::Capture, Role::Perception,
                      Role::Npu, Role::Codec, Role::Snapshot, Role::Storage, Role::Network, Role::Monitor}) {
        const auto p = policy(role);
        const bool big = role == Role::Ui || role == Role::Render || role == Role::Capture;
        assert(p.mask == (big ? 0xf0u : 0x0fu));
    }
    if (argc == 2 && std::strcmp(argv[1], "--live") == 0) {
        setenv("RKROBOT_CLUSTER_POLICY", "1", 1);
        verify(Role::Ui);
        std::thread child([] { verify(Role::Snapshot); verify(Role::Ui); });
        child.join();
        verify(Role::Capture); verify(Role::Render); verify(Role::Monitor);
        verify(Role::Codec); verify(Role::Npu);
        verify(Role::Perception);
        verify(Role::Npu);
        verify(Role::Ui);
    }
    std::puts("cluster role masks, priority and static perception placement passed");
}
