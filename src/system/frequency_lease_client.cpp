#include "frequency_lease_client.hpp"
#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace rkrobot
{
FrequencyLeaseClient::~FrequencyLeaseClient()
{
    disconnect();
}

void FrequencyLeaseClient::enable()
{
    enabled_ = true;
    state_ = "Unavailable";
}

void FrequencyLeaseClient::disconnect()
{
    if (descriptor_ >= 0)
    {
        close(descriptor_);
    }
    descriptor_ = -1;
    pending_ = false;
    state_ = enabled_ ? "Unavailable" : "Disabled";
}

void FrequencyLeaseClient::update(bool boost, FrequencyClock::time_point now)
{
    if (!enabled_)
    {
        return;
    }
    if (descriptor_ < 0 && now >= next_attempt_)
    {
        next_attempt_ = now + std::chrono::seconds(2);
        const int candidate = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (candidate < 0)
        {
            return;
        }
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::strcpy(address.sun_path, "/run/rk3576-frequency/control.sock");
        ucred peer{};
        socklen_t size = sizeof(peer);
        if (connect(candidate, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0
            || getsockopt(candidate, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || peer.uid != 0)
        {
            close(candidate);
            return;
        }
        descriptor_ = candidate;
        last_send_ = FrequencyClock::time_point{};
    }
    if (descriptor_ < 0)
    {
        return;
    }
    if (pending_)
    {
        char bytes[64]{};
        const auto size = recv(descriptor_, bytes, sizeof(bytes), MSG_DONTWAIT | MSG_TRUNC);
        if (size > 0 && std::size_t(size) < sizeof(bytes))
        {
            const std::string response(bytes, size);
            if (response != "Active" && response != "Idle" && response != "Satisfied"
                && response != "ResourceLimited" && response != "ExternalChange"
                && response != "Unsupported")
            {
                disconnect();
                return;
            }
            state_ = response;
            pending_ = false;
        }
        else if (size == 0 || (size < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
                 || now - last_send_ > std::chrono::milliseconds(500))
        {
            disconnect();
            return;
        }
    }
    if (!pending_
        && (last_send_ == FrequencyClock::time_point{} || boost != last_boost_
            || now - last_send_ >= std::chrono::seconds(1)))
    {
        const char command = boost ? 'B' : 'I';
        if (send(descriptor_, &command, 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1)
        {
            disconnect();
            return;
        }
        pending_ = true;
        last_boost_ = boost;
        last_send_ = now;
    }
}
} // namespace rkrobot
