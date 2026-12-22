#include "encoded_pool.hpp"
#include <array>
#include <atomic>
#include <thread>
#include <gst/app/gstappsrc.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace rkrobot
{
namespace
{
constexpr size_t readers = 4, credits = 3, slots = readers * credits;
constexpr size_t capacity = 2 * 1024 * 1024, extent = slots * capacity;
constexpr gint64 max_age_us = 100000;

struct Ticket
{
    uint64_t generation, pts, duration;
    int64_t sent;
    uint32_t slot, size, key, hevc;
};

struct Endpoint
{
    int fd = -1;
    unsigned char* base = nullptr;

    ~Endpoint()
    {
        if (fd >= 0)
        {
            close(fd);
        }
        if (base)
        {
            munmap(base, extent);
        }
    }

    void open_socket(const std::string& name, bool server)
    {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        if (name.empty() || name.size() >= sizeof(address.sun_path))
        {
            throw std::invalid_argument("Invalid encoded pool name");
        }
        std::memcpy(address.sun_path + 1, name.data(), name.size());
        auto length = offsetof(sockaddr_un, sun_path) + 1 + name.size();
        auto* addr = reinterpret_cast<sockaddr*>(&address);
        fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0
            || (server ? (bind(fd, addr, length) || listen(fd, readers))
                       : connect(fd, addr, length)))
        {
            throw std::runtime_error("Encoded pool socket unavailable");
        }
    }

    void map(int file, int access)
    {
        auto* mapped = mmap(nullptr, extent, access, MAP_SHARED, file, 0);
        close(file);
        if (mapped == MAP_FAILED)
        {
            throw std::runtime_error("Encoded pool mmap failed");
        }
        base = static_cast<unsigned char*>(mapped);
    }
};

bool trusted(int fd)
{
    ucred identity{};
    socklen_t size = sizeof(identity);
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &identity, &size) == 0
           && identity.uid == geteuid();
}

// Pass the read-only pool handle once. Thereafter each packet is one ticket or ACK.
int handshake(int socket, int file)
{
    char version = 1;
    iovec data{&version, 1};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    msghdr message{};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    if (file >= 0)
    {
        auto* c = CMSG_FIRSTHDR(&message);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(c), &file, sizeof(file));
        return sendmsg(socket, &message, MSG_NOSIGNAL) == 1 ? 0 : -1;
    }
    if (recvmsg(socket, &message, MSG_CMSG_CLOEXEC) != 1)
    {
        return -1;
    }
    auto* c = CMSG_FIRSTHDR(&message);
    if (!c || c->cmsg_type != SCM_RIGHTS || c->cmsg_level != SOL_SOCKET)
    {
        return -1;
    }
    std::memcpy(&file, CMSG_DATA(c), sizeof(file));
    if (version != 1 || c->cmsg_len != CMSG_LEN(sizeof(file)) || message.msg_flags & MSG_CTRUNC)
    {
        if (c->cmsg_len >= CMSG_LEN(2 * sizeof(int)))
        {
            close(reinterpret_cast<int*>(CMSG_DATA(c))[1]);
        }
        close(file);
        return -1;
    }
    return file;
}

struct Client
{
    int fd = -1;
    bool waiting = true;
    unsigned held = 0;
    std::array<uint64_t, slots> pending{};

    void reset()
    {
        if (fd >= 0)
        {
            close(fd);
        }
        *this = Client{};
    }

    void reclaim()
    {
        for (unsigned i = 0; i < credits; ++i)
        {
            Ticket ack{};
            auto n = recv(fd, &ack, sizeof(ack), MSG_TRUNC);
            if (n < 0 && (errno == EAGAIN || errno == EINTR))
            {
                break;
            }
            if (n != sizeof(ack) || ack.slot >= slots || !ack.generation
                || pending[ack.slot] != ack.generation)
            {
                reset();
                break;
            }
            if (!ack.size) waiting = true; // Reader skipped an expired AU.
            pending[ack.slot] = 0;
            --held;
        }
    }
};
} // namespace

struct EncodedPool::State : Endpoint
{
    std::atomic<bool> needs_keyframe{false};
    int readonly = -1;
    uint64_t generation = 0;
    std::array<Client, readers> clients{};

    ~State()
    {
        for (auto& client : clients)
        {
            client.reset();
        }
        if (readonly >= 0)
        {
            close(readonly);
        }
    }

    void accept_reader()
    {
        int peer = accept4(fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (peer < 0)
        {
            return;
        }
        for (auto& client : clients)
        {
            if (client.fd < 0 && trusted(peer) && handshake(peer, readonly) == 0)
            {
                client.fd = peer;
                return;
            }
        }
        close(peer);
    }
};

EncodedPool::EncodedPool(const std::string& name)
    : state(std::make_unique<State>())
{
    state->open_socket(name, true);
    int file = memfd_create("k7-encoded", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (file < 0 || ftruncate(file, extent)
        || fcntl(file, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) < 0)
    {
        if (file >= 0)
        {
            close(file);
        }
        throw std::runtime_error("Encoded pool allocation failed");
    }
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/fd/%d", file);
    state->readonly = open(path, O_RDONLY | O_CLOEXEC);
    state->map(file, PROT_READ | PROT_WRITE);
    if (state->readonly < 0)
    {
        throw std::runtime_error("Cannot export encoded pool");
    }
}

EncodedPool::~EncodedPool() = default;

bool EncodedPool::needs_keyframe() const noexcept
{
    return state->needs_keyframe.load(std::memory_order_relaxed);
}

void EncodedPool::publish(GstBuffer* au, bool hevc, GstClockTime origin) noexcept
{
    auto& s = *state;
    bool key = !GST_BUFFER_FLAG_IS_SET(au, GST_BUFFER_FLAG_DELTA_UNIT);
    size_t size = gst_buffer_get_size(au);
    std::array<bool, slots> busy{};
    bool wanted = false, waiting = false;
    s.accept_reader();
    for (auto& client : s.clients)
    {
        if (client.fd < 0)
        {
            continue;
        }
        client.reclaim();
        if (client.fd < 0)
        {
            continue;
        }
        for (size_t i = 0; i < slots; ++i)
        {
            busy[i] |= client.pending[i] != 0;
        }
        if (client.held == credits || !size || size > capacity)
        {
            client.waiting = true;
        }
        else if (key || !client.waiting)
        {
            wanted = true;
        }
        else
        {
            waiting = true;
        }
    }
    // Only request an IDR when a waiting reader has credit to receive it.
    s.needs_keyframe.store(waiting, std::memory_order_relaxed);
    if (!wanted)
    {
        return;
    }
    // A reader with credit implies at most slots-1 outstanding references.
    unsigned slot = 0;
    while (slot < slots && busy[slot])
    {
        ++slot;
    }
    if (slot == slots || gst_buffer_extract(au, 0, s.base + slot * capacity, size) != size)
    {
        for (auto& client : s.clients)
        {
            client.waiting = true;
        }
        return;
    }
    Ticket ticket{++s.generation,
                  GST_BUFFER_PTS(au) + origin,
                  GST_BUFFER_DURATION(au),
                  g_get_monotonic_time(),
                  slot,
                  static_cast<unsigned>(size),
                  key,
                  hevc};
    for (auto& client : s.clients)
    {
        if (client.fd < 0 || client.held == credits || (client.waiting && !key))
        {
            continue;
        }
        if (send(client.fd, &ticket, sizeof(ticket), MSG_NOSIGNAL) != sizeof(ticket))
        {
            client.reset();
            continue;
        }
        client.pending[slot] = ticket.generation;
        ++client.held;
        client.waiting = false;
    }
}

struct EncodedReader::State : Endpoint
{
    bool hevc{}, waiting = true;
};

EncodedReader::EncodedReader(const std::string& name, bool hevc)
    : state(std::make_unique<State>())
{
    state->hevc = hevc;
    state->open_socket(name, false);
    if (!trusted(state->fd))
    {
        throw std::runtime_error("Unexpected encoded pool owner");
    }
}

EncodedReader::~EncodedReader() = default;

GstBuffer* EncodedReader::next(int timeout_ms)
{
    auto& s = *state;
    pollfd descriptor{s.fd, POLLIN, 0};
    int result = poll(&descriptor, 1, timeout_ms);
    if (!result || (result < 0 && errno == EINTR))
    {
        return nullptr;
    }
    if (result < 0 || descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))
    {
        throw std::runtime_error("Encoded producer disconnected");
    }
    if (!s.base)
    {
        int file = handshake(s.fd, -1);

        struct stat info
        {
        };

        if (file < 0 || fstat(file, &info) || info.st_size != extent)
        {
            if (file >= 0)
            {
                close(file);
            }
            throw std::runtime_error("Invalid encoded pool");
        }
        s.map(file, PROT_READ);
        return nullptr;
    }
    Ticket t{};
    if (recv(s.fd, &t, sizeof(t), MSG_TRUNC) != sizeof(t) || t.slot >= slots || !t.size
        || t.size > capacity || t.hevc != s.hevc)
    {
        throw std::runtime_error("Incompatible encoded ticket");
    }
    GstBuffer* buffer = nullptr;
    if (g_get_monotonic_time() - t.sent > max_age_us)
    {
        s.waiting = true;
    }
    else if (!s.waiting || t.key)
    {
        buffer = gst_buffer_new_allocate(nullptr, t.size, nullptr);
        gst_buffer_fill(buffer, 0, s.base + t.slot * capacity, t.size);
        GST_BUFFER_PTS(buffer) = t.pts;
        GST_BUFFER_DURATION(buffer) = t.duration;
        if (!t.key)
        {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
        }
        if (s.waiting)
        {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
        }
        s.waiting = false;
    }
    if (!buffer) t.size = 0;
    if (send(s.fd, &t, sizeof(t), MSG_NOSIGNAL) != sizeof(t))
    {
        if (buffer)
        {
            gst_buffer_unref(buffer);
        }
        throw std::runtime_error("Encoded ACK failed");
    }
    return buffer;
}
} // namespace rkrobot

namespace rkrobot
{
namespace
{
class Subscription
{
    GstAppSrc* source;
    std::atomic<bool> stopping{false};
    std::thread worker;

    void stream(const std::string& name, bool hevc)
    {
        EncodedReader reader(name, hevc);
        bool waiting = true;
        GstClockTime origin = GST_CLOCK_TIME_NONE, offset = 0;
        while (!stopping)
        {
            auto* buffer = reader.next(50);
            if (!buffer)
            {
                continue;
            }
            auto* clock = gst_element_get_clock(GST_ELEMENT(source));
            const auto base = gst_element_get_base_time(GST_ELEMENT(source));
            const auto now = clock ? gst_clock_get_time(clock) : 0;
            if (clock)
            {
                gst_object_unref(clock);
            }
            auto pts = GST_BUFFER_PTS(buffer);
            if (!base || now < base || !GST_CLOCK_TIME_IS_VALID(pts)
                || gst_app_src_get_current_level_buffers(source) >= 3)
            {
                waiting = true;
            }
            else if (!waiting || !GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT))
            {
                if (waiting || GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT)
                    || pts < origin)
                {
                    origin = pts;
                    offset = now - base;
                    GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
                }
                GST_BUFFER_PTS(buffer) = offset + (pts - origin);
                waiting = gst_app_src_push_buffer(source, buffer) != GST_FLOW_OK;
                continue;
            }
            gst_buffer_unref(buffer);
        }
    }

  public:
    Subscription(GstAppSrc* input, std::string name, bool hevc)
        : source(input),
          worker(
              [this, name, hevc]
              {
                  while (!stopping)
                  {
                      try
                      {
                          stream(name, hevc);
                      }
                      catch (const std::exception&)
                      {
                          std::this_thread::sleep_for(std::chrono::milliseconds(100));
                      }
                  }
              })
    {
    }

    ~Subscription()
    {
        stopping = true;
        worker.join();
        gst_object_unref(source);
    }
};
} // namespace

void subscribe_encoded_pool(GstElement* pipeline, const std::string& name, bool hevc)
{
    auto* source = gst_bin_get_by_name(GST_BIN(pipeline), "shared_au");
    if (!source)
    {
        throw std::runtime_error("Missing shared_au appsrc");
    }
    g_object_set_data_full(G_OBJECT(pipeline),
                           "k7-pool-reader",
                           new Subscription(GST_APP_SRC(source), name, hevc),
                           [](gpointer value)
                           {
                               delete static_cast<Subscription*>(value);
                           });
}
} // namespace rkrobot
