#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <queue>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
using Clock = std::chrono::steady_clock;
volatile std::sig_atomic_t running = 1;

void stop(int)
{
    running = 0;
}

unsigned number(const char* text, unsigned minimum, unsigned maximum)
{
    std::size_t consumed = 0;
    const auto value = std::stoul(text, &consumed);
    if (consumed != std::string(text).size() || value < minimum || value > maximum)
    {
        throw std::invalid_argument("numeric argument out of range");
    }
    return static_cast<unsigned>(value);
}

bool same_endpoint(const sockaddr_in& left, const sockaddr_in& right)
{
    return left.sin_family == right.sin_family && left.sin_port == right.sin_port
           && left.sin_addr.s_addr == right.sin_addr.s_addr;
}

struct DelayedDatagram
{
    Clock::time_point ready;
    sockaddr_in destination{};
    std::vector<std::uint8_t> payload;
    bool from_server{};
};

struct EarlierDatagram
{
    bool operator()(const DelayedDatagram& left, const DelayedDatagram& right) const
    {
        return left.ready > right.ready;
    }
};
} // namespace

int main(int argc, char** argv)
{
    if (argc < 7 || argc > 11)
    {
        std::cerr << "usage: srt_blackhole_proxy LISTEN_PORT TARGET_IPV4 TARGET_PORT "
                     "BLACKHOLE_START_MS BLACKHOLE_DURATION_MS RUN_MS "
                     "[DROP_EVERY_N [DELAY_MS [JITTER_MS [READY_FILE]]]]\n";
        return 2;
    }

    int socket_fd = -1;
    try
    {
        const auto listen_port = number(argv[1], 1024, 65535);
        const auto target_port = number(argv[3], 1024, 65535);
        const auto drop_start_ms = number(argv[4], 0, 60000);
        const auto drop_duration_ms = number(argv[5], 0, 20000);
        const auto run_ms = number(argv[6], 1000, 120000);
        const auto drop_every_n = argc >= 8 ? number(argv[7], 0, 1000) : 0;
        const auto delay_ms = argc >= 9 ? number(argv[8], 0, 1000) : 0;
        const auto jitter_ms = argc >= 10 ? number(argv[9], 0, 1000) : 0;
        if (run_ms < drop_start_ms + drop_duration_ms || delay_ms + jitter_ms > 2000)
        {
            throw std::invalid_argument("run duration or delay range is inconsistent");
        }

        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_port = htons(target_port);
        if (inet_pton(AF_INET, argv[2], &target.sin_addr) != 1
            || target.sin_addr.s_addr == htonl(INADDR_ANY)
            || (listen_port == target_port && target.sin_addr.s_addr == htonl(INADDR_LOOPBACK)))
        {
            throw std::invalid_argument("target must be a distinct IPv4 endpoint");
        }

        socket_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (socket_fd < 0)
        {
            throw std::runtime_error("cannot create UDP proxy socket");
        }
        const int reuse = 1;
        setsockopt(socket_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_port = htons(listen_port);
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(socket_fd, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0)
        {
            throw std::runtime_error("cannot bind UDP proxy port");
        }

        std::signal(SIGINT, stop);
        std::signal(SIGTERM, stop);

        // Signal only after bind succeeds; private fixtures must use a fresh path.
        if (argc == 11)
        {
            const int ready = ::open(argv[10], O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
            if (ready < 0)
            {
                throw std::runtime_error("cannot create UDP proxy readiness file");
            }
            const bool written = ::write(ready, "ready\n", 6) == 6;
            const bool closed = ::close(ready) == 0;
            if (!written || !closed)
            {
                throw std::runtime_error("cannot write UDP proxy readiness file");
            }
        }

        bool have_client = false;
        sockaddr_in client{};
        std::uint64_t client_to_server = 0;
        std::uint64_t server_to_client = 0;
        std::uint64_t dropped_client_to_server = 0;
        std::uint64_t dropped_server_to_client = 0;
        std::uint64_t lost_client_to_server = 0;
        std::uint64_t lost_server_to_client = 0;
        std::uint64_t delayed_client_to_server = 0;
        std::uint64_t delayed_server_to_client = 0;
        std::uint64_t client_packets = 0;
        std::uint64_t server_packets = 0;
        std::uint64_t sequence = 0;
        std::priority_queue<DelayedDatagram, std::vector<DelayedDatagram>, EarlierDatagram> pending;
        std::size_t queue_peak = 0;
        std::array<std::uint8_t, 65536> buffer{};
        const auto began = Clock::now();

        while (running && Clock::now() - began < std::chrono::milliseconds(run_ms))
        {
            auto now = Clock::now();
            while (!pending.empty() && pending.top().ready <= now)
            {
                auto packet = pending.top();
                pending.pop();
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - began).count();
                const bool dropping =
                    elapsed >= drop_start_ms && elapsed < drop_start_ms + drop_duration_ms;
                if (dropping)
                {
                    packet.from_server ? ++dropped_server_to_client : ++dropped_client_to_server;
                    continue;
                }
                const auto sent = sendto(socket_fd,
                                         packet.payload.data(),
                                         packet.payload.size(),
                                         0,
                                         reinterpret_cast<const sockaddr*>(&packet.destination),
                                         sizeof(packet.destination));
                if (sent == static_cast<ssize_t>(packet.payload.size()))
                {
                    packet.from_server ? ++server_to_client : ++client_to_server;
                }
            }

            int timeout_ms = 100;
            if (!pending.empty())
            {
                const auto until_ready = std::chrono::duration_cast<std::chrono::milliseconds>(
                                             pending.top().ready - Clock::now())
                                             .count();
                timeout_ms = static_cast<int>(std::clamp<std::int64_t>(until_ready, 0, 100));
            }
            pollfd descriptor{socket_fd, POLLIN, 0};
            if (poll(&descriptor, 1, timeout_ms) <= 0 || !(descriptor.revents & POLLIN))
            {
                continue;
            }
            sockaddr_in source{};
            socklen_t source_size = sizeof(source);
            const auto size = recvfrom(socket_fd,
                                       buffer.data(),
                                       buffer.size(),
                                       0,
                                       reinterpret_cast<sockaddr*>(&source),
                                       &source_size);
            if (size <= 0)
            {
                continue;
            }

            now = Clock::now();
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::milliseconds>(now - began).count();
            const bool dropping =
                elapsed >= drop_start_ms && elapsed < drop_start_ms + drop_duration_ms;
            const bool from_server = same_endpoint(source, target);
            sockaddr_in destination{};
            if (from_server)
            {
                if (!have_client)
                {
                    continue;
                }
                destination = client;
                ++server_packets;
            }
            else
            {
                client = source;
                have_client = true;
                destination = target;
                ++client_packets;
            }
            if (dropping)
            {
                from_server ? ++dropped_server_to_client : ++dropped_client_to_server;
                continue;
            }
            const auto direction_packets = from_server ? server_packets : client_packets;
            if (drop_every_n && direction_packets % drop_every_n == 0)
            {
                from_server ? ++lost_server_to_client : ++lost_client_to_server;
                continue;
            }

            const auto added_jitter = jitter_ms ? (sequence * 17) % (jitter_ms + 1) : 0;
            ++sequence;
            const auto packet_delay = delay_ms + added_jitter;
            if (packet_delay)
            {
                if (pending.size() >= 4096)
                {
                    from_server ? ++lost_server_to_client : ++lost_client_to_server;
                    continue;
                }
                DelayedDatagram packet;
                packet.ready = now + std::chrono::milliseconds(packet_delay);
                packet.destination = destination;
                packet.payload.assign(buffer.begin(), buffer.begin() + size);
                packet.from_server = from_server;
                pending.push(std::move(packet));
                queue_peak = std::max(queue_peak, pending.size());
                from_server ? ++delayed_server_to_client : ++delayed_client_to_server;
            }
            else if (sendto(socket_fd,
                            buffer.data(),
                            size,
                            0,
                            reinterpret_cast<const sockaddr*>(&destination),
                            sizeof(destination))
                     == size)
            {
                from_server ? ++server_to_client : ++client_to_server;
            }
        }

        std::cout
            << "{\"elapsed_ms\":"
            << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count()
            << ",\"client_to_server\":" << client_to_server
            << ",\"server_to_client\":" << server_to_client
            << ",\"dropped_client_to_server\":" << dropped_client_to_server
            << ",\"dropped_server_to_client\":" << dropped_server_to_client
            << ",\"lost_client_to_server\":" << lost_client_to_server
            << ",\"lost_server_to_client\":" << lost_server_to_client
            << ",\"delayed_client_to_server\":" << delayed_client_to_server
            << ",\"delayed_server_to_client\":" << delayed_server_to_client
            << ",\"queue_peak\":" << queue_peak << "}\n";
        close(socket_fd);
        return 0;
    }
    catch (const std::exception& error)
    {
        if (socket_fd >= 0)
        {
            close(socket_fd);
        }
        std::cerr << error.what() << '\n';
        return 1;
    }
}
