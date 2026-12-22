#pragma once
#include <cstdint>
#include <array>
#include <functional>
#include <csignal>

namespace rkrobot::dmaipc
{
// FD tables support up to twelve slots; the owner negotiates the actual pool.
// Two slots are reserved for capture progress.
// Count shared physical slots once, even when both consumers hold the frame.
constexpr unsigned max_capture_buffer_count = 12;
constexpr unsigned default_capture_buffer_count = 8;
constexpr unsigned consumer_frame_limit = 8;
constexpr unsigned shared_frame_limit = max_capture_buffer_count - 2;

constexpr bool frame_credit_available(unsigned consumer_frames,
                                      unsigned shared_frames,
                                      bool slot_already_shared,
                                      unsigned pool_buffers)
{
    const unsigned shared_limit = pool_buffers - 2;
    const unsigned consumer_limit = shared_limit < consumer_frame_limit ? shared_limit : consumer_frame_limit;
    return consumer_frames < consumer_limit
           && (slot_already_shared || shared_frames < shared_limit);
}

struct CreditWaitResult
{
    bool recovered{};
    std::uint64_t elapsed_us{};
};

// Bounded ACK handoff; never modifies leases or authorizes buffer reuse.
CreditWaitResult wait_for_frame_credit(const std::array<int, 2>& sockets,
                                      const std::function<bool()>& available,
                                      const std::function<void()>& drain);

enum class Kind : std::uint32_t
{
    Hello = 1,
    Register = 2,
    Frame = 3,
    Release = 4,
    Stop = 5
};

// Same-host Linux protocol: contiguous NV12, one fd and two image planes.
// Hello.slot optionally advertises pool capacity (0 means legacy 12).
// Only Register carries SCM_RIGHTS. A live fd alone never authorizes reuse.
struct Packet
{
    std::uint32_t magic{0x524b444d}, version{2};
    Kind kind{Kind::Hello};
    std::uint32_t slot{}, sequence{}, width{}, height{}, stride{}, bytes{}, fps{60};
    std::uint64_t generation{}, token{}, timestamp_ns{};
};

static_assert(sizeof(Packet) == 64, "Wire layout changes require a protocol version bump");
enum class Receive
{
    Message,
    Empty,
    Closed
};
void send(int socket, const Packet& packet, int dma_fd = -1);
Receive receive(int socket, Packet& packet, int& received_fd, bool nonblocking = false);
int connect(const char* path);
void require_peer(int socket);
void bind_private(int socket, const char* path);
bool register_source();
int run_service(const char* path,
                unsigned seconds,
                const volatile std::sig_atomic_t* interrupted = nullptr,
                int ready_fd = -1);
} // namespace rkrobot::dmaipc
