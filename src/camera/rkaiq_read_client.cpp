#include "rkaiq_read_client.hpp"
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <limits>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace rkrobot
{
namespace
{
using Clock = std::chrono::steady_clock;
constexpr std::uint32_t magic = 0x4bffaa52;
constexpr std::uint32_t read_command = 1;
constexpr std::size_t header_size = 24;
constexpr std::size_t note_size = 128;
constexpr std::size_t reserved_size = 4;
constexpr std::size_t max_payload = 64 * 1024;

struct QuerySpec
{
    IspReadQuery query;
    const char* name;
    const char* path;
};

constexpr std::array<QuerySpec, 14> queries{
    {{IspReadQuery::Version, "version", "/uapi/0/ver_uapi/ver_info"},
     {IspReadQuery::WorkMode, "mode", "/uapi/0/system/work_mode"},
     {IspReadQuery::Scene, "scene", "/uapi/0/system/scene"},
     {IspReadQuery::Exposure, "exposure", "/uapi/0/ae_uapi/queryExpInfo"},
     {IspReadQuery::WhiteBalanceMode, "awb-mode", "/uapi/0/awb_uapi/mode"},
     {IspReadQuery::WhiteBalanceGain, "awb-gain", "/uapi/0/awb_uapi/wbgain"},
     {IspReadQuery::WhiteBalanceResult,
      "awb-result",
      "/uapi/0/measure_info/wb_log/info/awb_strategy_result"},
     {IspReadQuery::BayerNoiseReduction, "btnr", "/uapi/0/btnr_uapi/info"},
     {IspReadQuery::LumaNoiseReduction, "ynr", "/uapi/0/ynr_uapi/info"},
     {IspReadQuery::ChromaNoiseReduction, "cnr", "/uapi/0/cnr_uapi/info"},
     {IspReadQuery::Sharpness, "sharp", "/uapi/0/sharp_uapi/info"},
     {IspReadQuery::ColorSpace, "csm", "/uapi/0/csm_uapi/info"},
     {IspReadQuery::ColorCorrection, "ccm", "/uapi/0/ccm_uapi/info"},
     {IspReadQuery::LensShading, "lsc", "/uapi/0/lsc_uapi/info"}}};

const QuerySpec& specification(IspReadQuery query)
{
    for (const auto& entry : queries)
    {
        if (entry.query == query)
        {
            return entry;
        }
    }
    throw std::invalid_argument("Unknown ISP READ query enum");
}

struct FileDescriptor
{
    int value{-1};

    void close() noexcept
    {
        if (value >= 0)
        {
            ::close(value);
        }
        value = -1;
    }

    ~FileDescriptor()
    {
        close();
    }
};

void wait_ready(int fd, short events, Clock::time_point deadline)
{
    for (;;)
    {
        const auto now = Clock::now();
        if (now >= deadline)
        {
            throw std::runtime_error("RKAIQ READ deadline expired");
        }
        auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        pollfd item{fd, events, 0};
        const int ready = ::poll(&item, 1, static_cast<int>(remaining > 0 ? remaining : 1));
        if (ready < 0 && errno == EINTR)
        {
            continue;
        }
        if (ready < 0)
        {
            throw std::runtime_error("RKAIQ socket poll failed");
        }
        if (ready == 0)
        {
            continue;
        }
        if (Clock::now() >= deadline)
        {
            throw std::runtime_error("RKAIQ READ deadline expired");
        }
        if (item.revents & events)
        {
            return;
        }
        throw std::runtime_error("RKAIQ peer closed or socket failed");
    }
}

void transfer(
    int fd, std::uint8_t* bytes, std::size_t size, bool sending, Clock::time_point deadline)
{
    std::size_t offset = 0;
    while (offset < size)
    {
        wait_ready(fd, sending ? POLLOUT : POLLIN, deadline);
        const auto count = sending ? ::send(fd, bytes + offset, size - offset, MSG_NOSIGNAL)
                                   : ::recv(fd, bytes + offset, size - offset, 0);
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
        {
            continue;
        }
        if (count <= 0)
        {
            throw std::runtime_error("RKAIQ socket transfer incomplete");
        }
        offset += static_cast<std::size_t>(count);
    }
}

void append32(std::vector<std::uint8_t>& bytes, std::uint32_t value)
{
    for (unsigned shift = 0; shift < 32; shift += 8)
    {
        bytes.push_back((value >> shift) & 255);
    }
}

std::uint32_t read32(const std::array<std::uint8_t, header_size>& bytes, unsigned offset)
{
    std::uint32_t value = 0;
    for (unsigned shift = 0; shift < 32; shift += 8)
    {
        value |= std::uint32_t(bytes[offset++]) << shift;
    }
    return value;
}

std::vector<std::uint8_t> request(IspReadQuery query, std::uint32_t sequence)
{
    const std::string payload =
        std::string("[{\"op\":\"get\",\"path\":\"") + specification(query).path + "\"}]";
    std::vector<std::uint8_t> bytes;
    append32(bytes, magic);
    append32(bytes, read_command);
    append32(bytes, 0);
    append32(bytes, sequence);
    append32(bytes, static_cast<std::uint32_t>(payload.size()));
    append32(bytes, static_cast<std::uint32_t>(payload.size()));
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    bytes.resize(bytes.size() + reserved_size, 0);
    return bytes;
}
} // namespace

IspReadQuery parse_isp_read_query(const std::string& name)
{
    for (const auto& entry : queries)
    {
        if (name == entry.name)
        {
            return entry.query;
        }
    }
    throw std::invalid_argument("Unknown ISP READ query name");
}

const char* isp_read_query_name(IspReadQuery query)
{
    return specification(query).name;
}

const char* isp_read_query_path(IspReadQuery query)
{
    return specification(query).path;
}

struct RkaiqReadClient::Impl
{
    FileDescriptor socket;
    Clock::time_point deadline;
    std::uint32_t sequence{};
    ucred peer{};

    Impl(const std::string& path, unsigned timeout)
        : deadline(Clock::now() + std::chrono::milliseconds(timeout))
    {
        sockaddr_un endpoint{};
        if (path.empty() || path.size() >= sizeof(endpoint.sun_path)
            || path.find('\0') != std::string::npos || timeout < 50 || timeout > 10000)
        {
            throw std::invalid_argument("Invalid RKAIQ socket path or timeout (50..10000 ms)");
        }
        endpoint.sun_family = AF_UNIX;
        std::memcpy(endpoint.sun_path, path.c_str(), path.size() + 1);
        socket.value = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (socket.value < 0)
        {
            throw std::runtime_error("Cannot create RKAIQ socket");
        }
        if (::connect(socket.value, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint)) < 0)
        {
            if (errno != EINPROGRESS)
            {
                throw std::runtime_error(std::string("Cannot connect RKAIQ: ")
                                         + std::strerror(errno));
            }
            wait_ready(socket.value, POLLOUT, deadline);
            int error = 0;
            socklen_t size = sizeof(error);
            if (::getsockopt(socket.value, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error)
            {
                throw std::runtime_error("RKAIQ asynchronous connect failed");
            }
        }
        socklen_t size = sizeof(peer);
        if (::getsockopt(socket.value, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0
            || size != sizeof(peer))
        {
            throw std::runtime_error("Cannot identify RKAIQ socket peer");
        }
    }

    IspReadReply read(IspReadQuery query)
    {
        if (socket.value < 0)
        {
            throw std::runtime_error("RKAIQ client closed after a previous failure");
        }
        // Validate before any IO, including an invalid enum supplied by a caller.
        specification(query);
        sequence = sequence == std::numeric_limits<std::uint32_t>::max() ? 1 : sequence + 1;
        const auto started = Clock::now();
        try
        {
            auto bytes = request(query, sequence);
            transfer(socket.value, bytes.data(), bytes.size(), true, deadline);
            std::array<std::uint8_t, header_size> header{};
            transfer(socket.value, header.data(), header.size(), false, deadline);
            const auto payload_size = read32(header, 16);
            const auto total_size = read32(header, 20);
            const auto status = read32(header, 8);
            if (read32(header, 0) != magic || read32(header, 4) != read_command
                || read32(header, 12) != sequence || payload_size > max_payload
                || total_size != payload_size + header_size + note_size + reserved_size
                || (status != 0 && status != 0xff00))
            {
                throw std::runtime_error("RKAIQ response identity, size or vendor status rejected");
            }
            std::vector<std::uint8_t> body(total_size - header_size);
            transfer(socket.value, body.data(), body.size(), false, deadline);
            const auto note_end =
                static_cast<const std::uint8_t*>(std::memchr(body.data(), 0, note_size));
            const auto note_length = note_end ? std::size_t(note_end - body.data()) : note_size;
            IspReadReply result{
                query,
                sequence,
                status,
                std::string(reinterpret_cast<const char*>(body.data()), note_length),
                std::string(reinterpret_cast<const char*>(body.data() + note_size), payload_size),
                std::chrono::duration<double, std::milli>(Clock::now() - started).count()};
            // The vendor reserved tail is not a verified checksum.
            return result;
        }
        catch (...)
        {
            socket.close(); // Never reuse an ambiguous response stream after a failure.
            throw;
        }
    }
};

RkaiqReadClient::RkaiqReadClient(const std::string& path, unsigned timeout_ms)
    : impl_(std::make_unique<Impl>(path, timeout_ms))
{
}

RkaiqReadClient::~RkaiqReadClient() = default;

IspReadReply RkaiqReadClient::read(IspReadQuery query)
{
    return impl_->read(query);
}

int RkaiqReadClient::peer_pid() const
{
    return impl_->peer.pid;
}

unsigned RkaiqReadClient::peer_uid() const
{
    return impl_->peer.uid;
}
} // namespace rkrobot
